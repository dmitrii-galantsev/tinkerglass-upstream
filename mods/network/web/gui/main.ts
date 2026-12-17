// The goggles' PIN-guarded web GUI, served from the portal on port 80. It is one static page
// for iOS Safari, the captive-portal webview and PC browsers: cookie sessions with a token
// fallback for webviews that drop cookies, a responsive touch layout, the existing Screen Cast
// viewer in an iframe for live video (its own WebCodecs or fMP4/ManagedMediaSource path), the
// shared settings schema for every installed mod, bounded control actions, and the Fox Hunt
// companion (its reported UI state, HUD/calibration views, key sequences and saved calibrations).
import { drawFoxCanvas, type FoxSnapshot } from "./foxhud.ts";

interface BatteryState { soc: number; charging: boolean; temp_c10: number }
interface NetworkState { up: boolean; mode: string; address: string; ssid: string; portal: string; band: string; country: string }
interface CastState { running: boolean; network: boolean; value: string; detail: string; tone: string; http_port: number }
interface AppEntry { id: string; label: string }
interface State {
  ok: boolean; pin_digits: number; version: string; id: string; hostname: string; battery: BatteryState | null;
  network: NetworkState; screencast: CastState; apps: AppEntry[];
}
interface ConfigField {
  key: string; type: "bool" | "int" | "enum" | "string" | "pin"; label: string; live: boolean;
  secret?: boolean; digits?: number; value?: string; set?: boolean; options?: string[];
  min?: number; max?: number; step?: number; unit?: string; when?: Record<string, string[]>;
}
interface ModConfig { id: string; name: string; fields: ConfigField[] }
interface ConfigData { ok: boolean; pin_digits: number; mods: ModConfig[] }
interface ApiResult { status: number; ok: boolean; data: Record<string, unknown> | null }
type Tab = "live" | "fox" | "control" | "settings" | "info";
type LoadResult = "ok" | "auth" | "error";

const byId = <T extends HTMLElement>(id: string) => document.getElementById(id) as T;
const loginEl = byId<HTMLElement>("login");
const appEl = byId<HTMLElement>("app");
const pinEl = byId<HTMLInputElement>("pin");
const loginBtn = byId<HTMLButtonElement>("loginbtn");
const loginMsg = byId<HTMLDivElement>("loginmsg");
const loginNote = byId<HTMLParagraphElement>("login-note");
const chipsEl = byId<HTMLDivElement>("chips");
const logoutBtn = byId<HTMLButtonElement>("logout");
const toastEl = byId<HTMLDivElement>("toast");
const viewLive = byId<HTMLDivElement>("view-live");
const viewFox = byId<HTMLDivElement>("view-fox");
const viewControl = byId<HTMLDivElement>("view-control");
const viewSettings = byId<HTMLDivElement>("view-settings");
const viewInfo = byId<HTMLDivElement>("view-info");
const tabButtons = Array.from(document.querySelectorAll<HTMLButtonElement>("nav.tabs button[data-tab]"));

const TOKEN_KEY = "tgctl_token";
let token = "";
try { token = sessionStorage.getItem(TOKEN_KEY) ?? ""; } catch { token = ""; }

let current: State | null = null;
let config: ConfigData | null = null;
let activeTab: Tab = "live";
let appShown = false;
let configLoading = false;
let configLoaded = false;
let pollBusy = false;
let toastTimer = 0;
let liveSig = "";
let liveDetailEl: HTMLElement | null = null;
let controlBuilt = false;
let controlAppsSig = "";
let settingsNotice = "";
const openMods = new Set<string>();
let foxData: FoxSnapshot | null = null;
let foxInstalled = false;
let foxError = "";
let foxBusy = false;
let foxPollBusy = false;
let foxTimer = 0;
interface FoxShell {
  canvas: HTMLCanvasElement; statusTitle: HTMLElement; statusNote: HTMLElement; actions: HTMLElement;
  rowsCard: HTMLElement; rowsTitle: HTMLElement; rowsList: HTMLElement;
  calCard: HTMLElement; calActions: HTMLElement; calInfo: HTMLElement;
  modalCard: HTMLElement; modalTitle: HTMLElement; modalText: HTMLElement; modalActions: HTMLElement;
  fieldsCard: HTMLElement; fieldsTitle: HTMLElement; fieldsList: HTMLElement;
  setupWidth: HTMLSelectElement; setupProfile: HTMLSelectElement; setupFreq: HTMLInputElement; setupMsg: HTMLElement;
  savedList: HTMLElement; keys: HTMLElement;
}
let foxShell: FoxShell | null = null;

function setToken(v: string): void {
  token = v;
  try {
    if (v) sessionStorage.setItem(TOKEN_KEY, v);
    else sessionStorage.removeItem(TOKEN_KEY);
  } catch { /* private webviews may refuse storage */ }
}

function el<K extends keyof HTMLElementTagNameMap>(tag: K, cls = "", textContent?: string): HTMLElementTagNameMap[K] {
  const node = document.createElement(tag);
  if (cls) node.className = cls;
  if (textContent !== undefined) node.textContent = textContent;
  return node;
}

function button(label: string, cls = "", onClick?: () => void): HTMLButtonElement {
  const b = el("button", cls, label);
  b.type = "button";
  if (onClick) b.addEventListener("click", onClick);
  return b;
}

function icon(name: string, cls = ""): SVGElement {
  const wrap = document.createElement("span");
  wrap.innerHTML = `<svg class="ico${cls ? " " + cls : ""}" aria-hidden="true"><use href="#i-${name}"/></svg>`;
  return wrap.firstElementChild as SVGElement;
}

function labelButton(label: string, iconName: string, cls = "", onClick?: () => void, iconCls = ""): HTMLButtonElement {
  const b = button(label, cls, onClick);
  if (iconName) b.prepend(icon(iconName, iconCls));
  return b;
}

function toast(text: string, bad = false): void {
  toastEl.textContent = text;
  toastEl.classList.toggle("bad", bad);
  toastEl.hidden = false;
  window.clearTimeout(toastTimer);
  toastTimer = window.setTimeout(() => { toastEl.hidden = true; }, 2800);
}

async function api(path: string, init: { method?: string; body?: string } = {}): Promise<ApiResult> {
  const headers: Record<string, string> = {};
  if (token) headers["X-Tinkerglass-Control-Token"] = token;
  if (init.method === "POST") {
    headers["Content-Type"] = "application/x-www-form-urlencoded";
    headers["X-Tinkerglass-Control"] = "1";
  }
  try {
    const r = await fetch(path, { method: init.method ?? "GET", headers, body: init.body, credentials: "same-origin", cache: "no-store" });
    let data: Record<string, unknown> | null = null;
    try { data = await r.json() as Record<string, unknown>; } catch { data = null; }
    const ok = r.ok && (!data || data.ok !== false);
    return { status: r.status, ok, data };
  } catch {
    return { status: 0, ok: false, data: null };
  }
}

function errorText(r: ApiResult, fallback: string): string {
  const e = r.data && typeof r.data.error === "string" ? r.data.error : "";
  if (r.status === 429) return "Too many attempts. Wait a moment.";
  if (r.status === 401) return "PIN required.";
  if (r.status === 403) return "Not allowed.";
  if (r.status === 0) return "Connection lost.";
  return e || fallback;
}

function showLogin(note = "Enter the 4-digit control PIN."): void {
  appShown = false;
  viewLive.replaceChildren();
  liveDetailEl = null;
  loginNote.textContent = note;
  loginMsg.textContent = "";
  pinEl.value = "";
  appEl.classList.add("hidden");
  loginEl.classList.remove("hidden");
}

function showApp(): void {
  appShown = true;
  loginEl.classList.add("hidden");
  appEl.classList.remove("hidden");
}

async function loadState(): Promise<LoadResult> {
  const r = await api("/control/api/state");
  if (r.status === 401) return "auth";
  if (!r.ok || !r.data) return "error";
  current = r.data as unknown as State;
  if (!appShown) showApp();
  renderShell();
  return "ok";
}

async function refreshSoon(): Promise<void> {
  await new Promise((ok) => window.setTimeout(ok, 500));
  await loadState();
  await new Promise((ok) => window.setTimeout(ok, 1500));
  if (appShown) await loadState();
}

async function unlock(): Promise<void> {
  const pin = pinEl.value.trim();
  loginMsg.textContent = "";
  if (!/^\d{4}$/.test(pin)) {
    loginMsg.textContent = "Enter 4 digits.";
    return;
  }
  setToken("");
  const normal = await api("/control/api/login", { method: "POST", body: `pin=${encodeURIComponent(pin)}` });
  if (!normal.ok) {
    pinEl.value = "";
    loginMsg.textContent = errorText(normal, "Not accepted.");
    return;
  }
  let res = await loadState();
  if (res === "auth") {
    // Some captive webviews do not store cookies for same-origin fetch requests. Ask for a
    // session token and send it in a header instead.
    const fallback = await api("/control/api/login", { method: "POST", body: `pin=${encodeURIComponent(pin)}&token=1` });
    const t = fallback.data && typeof fallback.data.token === "string" ? fallback.data.token : "";
    if (fallback.ok && t) {
      setToken(t);
      res = await loadState();
    }
  }
  pinEl.value = "";
  if (res !== "ok") {
    setToken("");
    showLogin();
    loginMsg.textContent = "Session unavailable. Try again.";
  }
}

let pollTimer = 0;
function startPolling(): void {
  if (pollTimer) return;
  pollTimer = window.setInterval(() => {
    if (!appShown || pollBusy || document.visibilityState === "hidden") return;
    pollBusy = true;
    void loadState().then((r) => {
      if (r === "auth") showLogin("Session ended. Enter the PIN again.");
    }).finally(() => { pollBusy = false; });
  }, 4000);
}

async function act(action: string, extra = ""): Promise<void> {
  const body = `action=${encodeURIComponent(action)}${extra ? `&${extra}` : ""}`;
  const r = await api("/control/api/action", { method: "POST", body });
  if (r.status === 401) { showLogin("Session ended. Enter the PIN again."); return; }
  if (!r.ok) { toast(errorText(r, "Not done."), true); return; }
  if (action === "key") {
    const sent = document.getElementById("sent");
    if (sent) sent.textContent = `${new URLSearchParams(extra).get("key")} sent`;
    return;
  }
  toast(action === "power" ? "Power request sent." : action === "screencast" ? "Screen Cast request sent." : action === "reload" ? "UI reload requested." : "Done.");
  void refreshSoon();
}

function chip(iconName: string, value: string, title: string): HTMLElement {
  const c = el("span", "chip");
  c.title = title;
  c.append(icon(iconName, "xs"), el("b", "", value));
  return c;
}

function renderChips(): void {
  if (!current) return;
  chipsEl.replaceChildren();
  const b = current.battery;
  const bt = b ? `Battery ${b.soc}%, ${(b.temp_c10 / 10).toFixed(1)} C${b.charging ? ", charging" : ""}` : "Battery not reported";
  chipsEl.append(chip("bolt", b ? `${b.soc}%` : "--", bt));
  const n = current.network;
  const net = n.up ? `${n.mode === "join" ? "LAN" : "Hotspot"} ${n.address}` : "off";
  const nt = n.up ? (n.mode === "join" ? `Joined network ${n.address}` : `Hotspot ${n.address}`) : "Network link off";
  chipsEl.append(chip("wifi", net, nt));
  const s = current.screencast;
  const cast = !s.running ? "off" : !s.network ? "USB" : n.up ? "LAN live" : "No link";
  chipsEl.append(chip("cast", cast, "Screen Cast"));
}

function updateTabs(): void {
  const sections: [Tab, HTMLElement][] = [["fox", viewFox], ["control", viewControl], ["settings", viewSettings], ["info", viewInfo]];
  for (const [name, node] of sections) node.classList.toggle("hidden", name !== activeTab);
  for (const b of tabButtons) b.setAttribute("aria-selected", b.dataset.tab === activeTab ? "true" : "false");
  renderLive();
}

function selectTab(t: Tab): void {
  activeTab = t;
  updateTabs();
  if (t === "fox") { ensureFoxShell(); renderFoxView(); void pollFox(); }
  else if (t === "control") renderControl();
  else if (t === "settings") { renderSettings(); if (!configLoaded && !configLoading) void loadConfig(); }
  else if (t === "info") renderInfo();
}

function renderShell(): void {
  renderChips();
  updateTabs();
  if (activeTab === "fox") { if (foxShell) renderFoxView(); }
  else if (activeTab === "control") renderControl();
  else if (activeTab === "info") renderInfo();
}

function renderLive(): void {
  if (!current) return;
  const s = current.screencast;
  const { address, up } = current.network;
  const live = s.running && s.network && up && /^\d{1,3}(?:\.\d{1,3}){3}$/.test(address);
  const preview = activeTab !== "live";
  viewLive.classList.toggle("hidden", preview && !live);
  viewLive.classList.toggle("preview", preview);
  const sig = live ? `http://${address}:${s.http_port}/` : `${s.running}|${s.network}|${up}`;
  const reuse = sig === liveSig && viewLive.firstChild;
  if (!reuse) viewLive.classList.remove("folded");
  appEl.classList.toggle("split", activeTab === "control" && live && !viewLive.classList.contains("folded"));
  if (reuse) {
    if (liveDetailEl) liveDetailEl.textContent = s.detail || s.value || "";
    return;
  }
  liveSig = sig;
  viewLive.replaceChildren();
  liveDetailEl = null;
  const card = el("div", "card");
  if (live) {
    const wrap = el("div", "frame-wrap");
    const frame = el("iframe");
    frame.src = sig;
    frame.title = "Screen Cast live view";
    frame.setAttribute("allow", "autoplay; fullscreen");
    frame.setAttribute("allowfullscreen", "");
    frame.setAttribute("referrerpolicy", "no-referrer");
    wrap.append(frame);
    card.append(wrap);
    const bar = el("div", "livebar");
    liveDetailEl = el("span", "muted small detail", s.detail || s.value || "Live over the network");
    const stop = labelButton("Stop", "stop", "danger btn-sm", () => void act("screencast", "state=off"));
    stop.setAttribute("aria-label", "Stop Screen Cast");
    const restart = labelButton("Restart", "refresh", "btn-sm", async () => {
      await act("screencast", "state=off");
      await new Promise((ok) => window.setTimeout(ok, 1800));
      await act("screencast", "state=on");
    });
    restart.title = "Stop and restart Screen Cast";
    bar.append(liveDetailEl, stop, restart);
    const tools = el("div", "tools");
    const toggle = button("Hide preview", "", () => {
      toggle.textContent = viewLive.classList.toggle("folded") ? "Show preview" : "Hide preview";
      renderLive();
    });
    tools.append(labelButton("Expand", "cast", "", () => selectTab("live")), toggle);
    card.append(bar, tools);
  } else if (s.running) {
    card.append(el("p", "muted small node", s.network ? "Network link lost. Check Network on the goggles." :
      "Screen Cast is running, but not on the network link. Stop it, then start it on the network to watch here."));
    liveDetailEl = el("p", "small mono muted node", s.value || s.detail || "");
    card.append(liveDetailEl);
    const stop = labelButton("Stop Screen Cast", "stop", "danger btn-sm", () => void act("screencast", "state=off"));
    card.append(stop);
  } else {
    card.append(el("p", "muted small node", current.network.up
      ? "Screen Cast is off. Start it on the network link to watch the goggles here."
      : "The network link is off. Start the Network switch on the goggles first."));
    const start = labelButton("Start Screen Cast", "play", "primary", () => void act("screencast", "state=on"));
    start.disabled = !current.network.up;
    card.append(start);
  }
  viewLive.append(card);
}

function renderControl(): void {
  if (!controlBuilt) {
    controlBuilt = true;
    viewControl.replaceChildren();
    const padCard = el("div", "card");
    const heading = el("h2", "row between", "Buttons");
    const sent = el("output");
    sent.id = "sent";
    heading.append(sent);
    padCard.append(heading);
    const pad = el("div", "pad");
    const blank = () => el("span", "blank");
    const keyButton = (iconName: string, rot: string, label: string, key: string): HTMLButtonElement => {
      const b = button("", "", () => void act("key", `key=${key}`));
      b.append(icon(iconName, rot));
      b.setAttribute("aria-label", label);
      return b;
    };
    pad.append(blank(), keyButton("chevron", "r270", "Up", "UP"), blank());
    pad.append(keyButton("chevron", "r180", "Left", "LEFT"), labelButton("OK", "check", "ok", () => void act("key", "key=OK")), keyButton("chevron", "", "Right", "RIGHT"));
    pad.append(blank(), keyButton("chevron", "r90", "Down", "DOWN"), blank());
    pad.append(labelButton("Back", "chevron", "back", () => void act("key", "key=BACK"), "r180"));
    padCard.append(pad);
    viewControl.append(padCard);

    const appCard = el("div", "card");
    appCard.append(el("h2", "", "Apps"));
    const appsWrap = el("div", "apps");
    appsWrap.id = "gui-apps";
    appCard.append(appsWrap);
    viewControl.append(appCard);

    const powerCard = el("div", "card");
    powerCard.append(el("h2", "", "System"));
    const prow = el("div", "row");
    prow.append(
      labelButton("Reload UI", "refresh", "", () => { if (window.confirm("Reload the goggles' UI?")) void act("reload"); }),
      labelButton("Reboot", "reboot", "", () => { if (window.confirm("Reboot the goggles?")) void act("power", "mode=reboot"); }),
      labelButton("Power off", "power", "danger", () => { if (window.confirm("Power off the goggles?")) void act("power", "mode=off"); }),
    );
    powerCard.append(prow);
    const note = el("p", "muted small node", "Acts on the goggles. The network link drops on restart or power off.");
    note.style.margin = "6px 0 0";
    powerCard.append(note);
    viewControl.append(powerCard);
  }
  renderControlApps();
}

function renderControlApps(): void {
  const wrap = document.getElementById("gui-apps");
  if (!wrap || !current) return;
  const sig = current.apps.map((a) => `${a.id}\u001f${a.label}`).join("\u001e");
  if (sig === controlAppsSig) return;
  controlAppsSig = sig;
  wrap.replaceChildren();
  if (!current.apps.length) {
    wrap.append(el("p", "muted small", "No launchable apps are installed."));
    return;
  }
  for (const a of current.apps) {
    const b = button(a.label, "", () => void act("launch", `entry=${encodeURIComponent(a.id)}`));
    b.append(icon("chevron"));
    b.title = `Open ${a.label}`;
    wrap.append(b);
  }
}

function renderInfo(): void {
  if (!current) return;
  viewInfo.replaceChildren();
  const s = current;
  const card = el("div", "card");
  card.append(el("h2", "", "Status"));
  const dl = el("dl", "defs");
  const add = (k: string, v: string) => { dl.append(el("dt", "", k), el("dd", "", v)); };
  add("Version", s.version);
  add("Goggles name", s.hostname || "tinkerglass.local");
  add("Battery", s.battery ? `${s.battery.soc}%${s.battery.charging ? ", charging" : ""}, ${(s.battery.temp_c10 / 10).toFixed(1)} C` : "not reported");
  add("Network", s.network.up ? `${s.network.mode === "join" ? "joined network" : "hotspot"}, ${s.network.address}` : "off");
  if (s.network.ssid) add("Network name", s.network.ssid);
  if (s.network.band) add("Band", s.network.band);
  if (s.network.country) add("Country", s.network.country);
  add("Welcome page", s.network.portal ? "on" : "off or not running");
  add("Screen Cast", s.screencast.running ? `${s.screencast.value || "running"}${s.screencast.detail ? ", " + s.screencast.detail : ""}` : "off");
  add("Live view port", String(s.screencast.http_port));
  add("Apps", s.apps.length ? s.apps.map((a) => a.label).join(", ") : "none");
  card.append(dl);
  viewInfo.append(card);
}

const FOX_KEY_NAMES = ["UP", "DOWN", "LEFT", "RIGHT", "OK", "BACK"] as const;
const FOX_LABEL: Record<string, string> = {
  state: "State", channel: "Channel", bw: "Width", level_db: "Level dBm", ant: "Antennas", conf: "Confidence",
  az: "Azimuth", el: "Elevation", range: "Range", dist_m: "Distance m", cal: "Calibration", radio: "Radio",
  fps: "HUD fps", marks: "Marks", cal_mode: "Mode", cal_step: "Step", cal_progress: "Progress %",
  cal_hint: "Hint", cal_why: "Why", cal_kept: "Saved kept",
  "plog.state": "Phase log state", "plog.why": "Phase log reason", "plog.step": "Step", "plog.t_s": "Time s",
  "plog.seg": "Segments", "plog.restarts": "Restarts", "plog.pauses": "Pauses", "plog.flips": "Flips",
  "plog.lost": "Lost", "plog.gain": "Gain", "plog.marks": "Marks", "plog.dir": "Direction", "plog.imu_hz": "IMU Hz",
  "plog.level": "Antenna levels", "plog.unit": "Unit", "plog.phase": "Phase", "plog.coh": "Coherence",
  "plog.find": "Find", "plog.drop": "Drop", "plog.find_chain": "Find chain", "plog.yaw": "Yaw", "plog.pitch": "Pitch", "plog.roll": "Roll",
  "map.on": "Map antennas", "map.step": "Map step", "map.n": "Map position", "map.phase": "Map phase", "map.bar": "Map progress %",
  "map.src": "Map source", "map.base": "Map baseline", "map.drop": "Map drop", "map.roll": "Map roll", "map.verdict": "Map verdict",
  "map.result": "Map result", "map.hit": "Map hit", "map.place": "Map places", "map.conf": "Map confidence", "map.placed": "Map placed",
  "map.saved": "Map saved", "map.steps": "Map steps", "map.last": "Map last",
  "axes.on": "Axes check", "axes.step": "Axes step", "axes.phase": "Axes phase", "axes.bar": "Axes progress %", "axes.yaw": "Axes yaw",
  "axes.pitch": "Axes pitch", "axes.roll": "Axes roll", "axes.verdict": "Axes verdict", "axes.result": "Axes result",
  "axes.rest_drift": "Axes rest drift", "axes.drift": "Axes drift", "axes.scale": "Axes scale", "axes.passed": "Axes passed",
  "axes.saved": "Axes saved", "axes.axes": "Axes verdicts", "axes.steps": "Axes steps", "axes.mark": "Axes mark",
};
const foxLabel = (k: string) => FOX_LABEL[k] ?? k.replace(/_/g, " ").replace(/\./g, " ");

function ensureFoxShell(): void {
  if (foxShell) return;
  viewFox.replaceChildren();
  const c1 = el("div", "card");
  const h = el("div", "foxhead");
  h.append(icon("antenna", "sm"), el("span", "", "Fox Hunt companion"));
  c1.append(h);
  const canvas = el("canvas", "foxcanvas");
  canvas.id = "fox-canvas";
  canvas.width = 800; canvas.height = 450;
  c1.append(canvas);
  const statusTitle = el("h3", "fox-status", "");
  statusTitle.id = "fox-status";
  const statusNote = el("p", "foxnote", "");
  statusNote.id = "fox-note";
  const actions = el("div", "row");
  actions.id = "fox-actions";
  actions.style.marginTop = "8px";
  c1.append(statusTitle, statusNote, actions);
  viewFox.append(c1);

  const rowsCard = el("div", "card hidden");
  rowsCard.id = "fox-rows-card";
  const rowsTitle = el("h2", "", "Rows");
  const rowsList = el("div", "foxgrid");
  rowsList.id = "fox-rows";
  rowsCard.append(rowsTitle, rowsList);
  viewFox.append(rowsCard);

  const calCard = el("div", "card hidden");
  calCard.id = "fox-cal-card";
  calCard.append(el("h2", "", "Learn antennas"));
  const calActions = el("div", "row");
  calActions.id = "fox-cal-actions";
  calActions.style.marginBottom = "8px";
  const calInfo = el("dl", "defs");
  calInfo.id = "fox-cal-info";
  calCard.append(calActions, calInfo);
  viewFox.append(calCard);

  const modalCard = el("div", "card hidden");
  modalCard.id = "fox-modal-card";
  const modalTitle = el("h3", "", "");
  const modalText = el("p", "muted small", "");
  const modalActions = el("div", "row");
  modalCard.append(modalTitle, modalText, modalActions);
  viewFox.append(modalCard);

  const fieldsCard = el("details", "card fold hidden");
  fieldsCard.id = "fox-fields-card";
  const fieldsSum = el("summary");
  const fieldsTitle = el("span", "", "Live state");
  fieldsSum.append(fieldsTitle, icon("chevron", "chev"));
  const fieldsBody = el("div", "foldbody");
  const fieldsList = el("dl", "defs");
  fieldsList.id = "fox-fields";
  fieldsBody.append(fieldsList);
  fieldsCard.append(fieldsSum, fieldsBody);
  viewFox.append(fieldsCard);

  const setupCard = el("details", "card fold");
  setupCard.id = "fox-setup-card";
  const setupSum = el("summary");
  setupSum.append(el("span", "", "Hunt setup"), icon("chevron", "chev"));
  setupCard.append(setupSum);
  const setupBody = el("div", "foldbody");
  const grid = el("div", "setupgrid");
  const labW = el("label", "", "Receive width (MHz)");
  const setupWidth = el("select");
  setupWidth.id = "fox-setup-width";
  for (const w of ["10", "20"]) { const o = el("option", "", w + " MHz"); o.value = w; setupWidth.append(o); }
  labW.append(setupWidth);
  const labP = el("label", "", "Antenna profile");
  const setupProfile = el("select");
  setupProfile.id = "fox-setup-profile";
  for (const p of ["Default", "2", "3"]) { const o = el("option", "", p); o.value = p; setupProfile.append(o); }
  labP.append(setupProfile);
  const labF = el("label", "", "Last channel (MHz)");
  const setupFreq = el("input");
  setupFreq.id = "fox-setup-freq";
  setupFreq.type = "number";
  setupFreq.min = "0"; setupFreq.max = "5969"; setupFreq.step = "1";
  setupFreq.inputMode = "numeric";
  labF.append(setupFreq);
  grid.append(labW, labP, labF);
  setupBody.append(grid);
  const setupRow = el("div", "row");
  setupRow.style.marginTop = "8px";
  const saveBtn = labelButton("Save setup", "check", "primary btn-sm", () => void saveFoxSetup());
  saveBtn.id = "fox-setup-save";
  const toggleW = button("Toggle width", "", () => void foxToggleWidth());
  toggleW.id = "fox-toggle-width";
  setupRow.append(saveBtn, toggleW);
  setupBody.append(setupRow);
  const setupMsg = el("div", "msg");
  setupMsg.id = "fox-setup-msg";
  setupBody.append(setupMsg);
  setupBody.append(el("h3", "subhead", "Saved calibration profiles"));
  const savedList = el("div", "saved");
  savedList.id = "fox-saved";
  setupBody.append(savedList);
  setupCard.append(setupBody);
  viewFox.append(setupCard);

  const keysCard = el("details", "card fold");
  const keysSum = el("summary");
  keysSum.append(el("span", "", "Raw keys"), icon("chevron", "chev"));
  const keysBody = el("div", "foldbody");
  const keys = el("div", "keys6");
  const keyIcons: Record<string, [string, string]> = {
    UP: ["chevron", "r270"], DOWN: ["chevron", "r90"], LEFT: ["chevron", "r180"],
    RIGHT: ["chevron", ""], OK: ["check", ""], BACK: ["chevron", "r180"],
  };
  for (const k of FOX_KEY_NAMES) {
    const b = button("", "", () => void foxSeq([k]));
    b.append(icon(keyIcons[k][0], keyIcons[k][1]));
    b.setAttribute("aria-label", k);
    b.title = k;
    b.dataset.foxkey = k;
    keys.append(b);
  }
  keysBody.append(keys);
  keysCard.append(keysSum, keysBody);
  viewFox.append(keysCard);

  foxShell = { canvas, statusTitle, statusNote, actions, rowsCard, rowsTitle, rowsList, calCard, calActions, calInfo, modalCard, modalTitle, modalText, modalActions, fieldsCard, fieldsTitle, fieldsList, setupWidth, setupProfile, setupFreq, setupMsg, savedList, keys };
}

function setDisabled(root: HTMLElement, disabled: boolean): void {
  root.querySelectorAll<HTMLButtonElement | HTMLInputElement | HTMLSelectElement>("button, input, select").forEach((b) => { b.disabled = disabled; });
}

function foxActionButton(label: string, keys: string[], cls = "", confirmMsg = "", iconName = "", iconCls = ""): HTMLButtonElement {
  const b = button(label, cls, () => {
    if (foxBusy) return;
    if (confirmMsg && !window.confirm(confirmMsg)) return;
    void foxSeq(keys);
  });
  if (iconName) b.prepend(icon(iconName, iconCls));
  b.disabled = foxBusy;
  return b;
}

async function foxSeq(keys: string[]): Promise<boolean> {
  if (!foxData || !foxData.active) { toast("Open Fox Hunt first.", true); return false; }
  if (foxBusy) return false;
  if (!keys.length || keys.length > 12) { toast("Too many keys.", true); return false; }
  for (const k of keys) if (!(FOX_KEY_NAMES as readonly string[]).includes(k)) { toast("Bad key.", true); return false; }
  foxBusy = true;
  renderFoxView();
  const body = `op=seq&keys=${encodeURIComponent(keys.join(","))}&pid=${foxData.pid}&keycount=${foxData.keys}&dropped=${foxData.dropped}`;
  const r = await api("/control/api/fox", { method: "POST", body });
  foxBusy = false;
  if (r.status === 401) { showLogin("Session ended. Enter the PIN again."); return false; }
  const data = r.data as unknown as { fox?: FoxSnapshot; error?: string; stop?: string; installed?: boolean; done?: number } | null;
  if (data) {
    if (data.fox) foxData = data.fox;
    if (typeof data.installed === "boolean") foxInstalled = data.installed;
  }
  if (!r.ok) {
    const why = data && typeof data.error === "string" ? data.error : "Fox Hunt did not take the key.";
    const stop = data && typeof data.stop === "string" ? data.stop : "";
    toast(why + (stop && stop !== "closed" ? ` (${stop})` : ""), true);
    renderFoxView();
    scheduleFoxPoll();
    return false;
  }
  renderFoxView();
  scheduleFoxPoll();
  return true;
}

async function foxLaunch(): Promise<void> {
  if (foxBusy) return;
  foxBusy = true;
  renderFoxView();
  const r = await api("/control/api/fox", { method: "POST", body: "op=launch" });
  foxBusy = false;
  if (r.status === 401) { showLogin("Session ended. Enter the PIN again."); return; }
  const data = r.data as unknown as { fox?: FoxSnapshot; installed?: boolean; error?: string; already?: boolean } | null;
  if (data) {
    if (data.fox) foxData = data.fox;
    if (typeof data.installed === "boolean") foxInstalled = data.installed;
  }
  if (!r.ok) { toast(errorText(r, "Cannot start Fox Hunt."), true); renderFoxView(); return; }
  toast(data && data.already ? "Fox Hunt is already open." : "Starting Fox Hunt...");
  renderFoxView();
  window.setTimeout(() => void pollFox(), 700);
  window.setTimeout(() => void pollFox(), 1800);
  window.setTimeout(() => void pollFox(), 3500);
}

function scheduleFoxPoll(): void {
  window.setTimeout(() => void pollFox(), 150);
  window.setTimeout(() => void pollFox(), 700);
}

async function pollFox(): Promise<void> {
  if (foxPollBusy || foxBusy || !appShown) return;
  foxPollBusy = true;
  const r = await api("/control/api/fox");
  foxPollBusy = false;
  if (r.status === 401) { showLogin("Session ended. Enter the PIN again."); return; }
  if (!r.ok || !r.data) {
    foxError = errorText(r, "Fox Hunt state unavailable.");
    if (activeTab === "fox") renderFoxView();
    return;
  }
  foxError = "";
  const data = r.data as unknown as { installed?: boolean; fox?: FoxSnapshot };
  if (typeof data.installed === "boolean") foxInstalled = data.installed;
  if (data.fox) foxData = data.fox;
  if (activeTab === "fox") renderFoxView();
}

function startFoxPolling(): void {
  if (foxTimer) return;
  foxTimer = window.setInterval(() => {
    if (!appShown || activeTab !== "fox" || foxPollBusy || foxBusy || document.visibilityState === "hidden") return;
    void pollFox();
  }, 1200);
}

function rowKeysTo(pos: number, f: FoxSnapshot): string[] {
  const n = f.rows.length;
  if (pos < 0 || pos >= n) return [];
  let cur = f.rows.findIndex((r) => r.selected);
  if (cur < 0) cur = clampIndex(f.sel, 0, n - 1);
  const down = (pos - cur + n) % n, up = (cur - pos + n) % n;
  return down <= up ? Array.from({ length: down }, () => "DOWN") : Array.from({ length: up }, () => "UP");
}
function clampIndex(x: number, a: number, b: number): number { return x < a ? a : x > b ? b : x; }

async function foxTapRow(rowIndex: number): Promise<boolean> {
  if (!foxData || !foxData.active) return false;
  const pos = foxData.rows.findIndex((r) => r.index === rowIndex);
  if (pos < 0) return false;
  const keys = [...rowKeysTo(pos, foxData), "OK"];
  return foxSeq(keys);
}

async function foxPanelRow(label: string, thenKey: string): Promise<boolean> {
  if (!foxData || !foxData.active) return false;
  if (foxData.screen === "hunt") {
    if (!(await foxSeq(["OK"]))) return false;
  }
  if (!foxData || !foxData.active) return false;
  if (foxData.screen !== "panel" && foxData.screen !== "pick") {
    toast("Open the panel or channel picker first.", true);
    return false;
  }
  const pos = foxData.rows.findIndex((r) => r.label.toLowerCase() === label.toLowerCase());
  if (pos < 0) { toast(`${label} is not on this screen.`, true); return false; }
  return foxSeq([...rowKeysTo(pos, foxData), thenKey]);
}

async function foxLearn(): Promise<void> {
  if (!foxData || !foxData.active) return;
  if (foxData.screen === "cal") { toast("Learn antennas is already open."); return; }
  if (foxData.screen === "pick") { toast("Pick a channel and take it, then learn antennas from the hunt."); return; }
  if (foxData.screen === "hunt") {
    if (!(await foxSeq(["OK"]))) return;
  }
  if (foxData?.screen === "panel") await foxPanelRow("Learn antennas", "OK");
  else if (foxData?.screen !== "cal") toast("Open Fox Hunt's panel first.", true);
}

async function foxToggleWidth(): Promise<void> {
  if (!foxData || !foxData.active) return;
  if (foxData.screen === "cal" || foxData.screen === "phase") { toast("Leave this screen first."); return; }
  if (foxData.screen === "panel" || foxData.screen === "pick") await foxPanelRow("Width", "OK");
  else if (foxData.screen === "hunt") {
    if (!(await foxSeq(["OK"]))) return;
    if ((foxData as FoxSnapshot | null)?.screen === "panel") await foxPanelRow("Width", "OK");
  } else toast("Open Fox Hunt first.", true);
}

async function saveFoxSetup(): Promise<void> {
  if (!foxShell) return;
  const msg = foxShell.setupMsg;
  msg.textContent = "";
  msg.classList.remove("ok");
  const width = foxShell.setupWidth.value;
  const profile = foxShell.setupProfile.value;
  const fraw = foxShell.setupFreq.value.trim();
  const freq = fraw === "" ? 0 : Number(fraw);
  if (!Number.isInteger(freq) || (freq !== 0 && (freq < 5470 || freq > 5969))) {
    msg.textContent = "Last channel must be 0 or 5470 to 5969 MHz.";
    return;
  }
  const body = `mod=foxhunt&width=${encodeURIComponent(width)}&profile=${encodeURIComponent(profile)}&freq_mhz=${encodeURIComponent(String(freq))}&apply=1`;
  const r = await api("/control/api/config", { method: "POST", body });
  if (r.status === 401) { showLogin("Session ended. Enter the PIN again."); return; }
  if (!r.ok) { msg.textContent = errorText(r, "Setup not saved."); return; }
  msg.textContent = "Saved. Fox Hunt reads its config while running.";
  msg.classList.add("ok");
  if (foxData) { foxData.setup = { profile, width: Number(width), freq_mhz: freq }; }
  toast("Fox Hunt setup saved.");
  scheduleFoxPoll();
  window.setTimeout(() => void pollFox(), 900);
}

function foxRowsView(): void {
  if (!foxShell) return;
  const f = foxData;
  const shell = foxShell;
  const showRows = !!f && f.active && f.screen !== "cal" && f.rows.length > 0;
  shell.rowsCard.classList.toggle("hidden", !showRows);
  if (!f || !showRows) return;
  const titles: Record<string, string> = { pick: "Channels", panel: "Fox Hunt panel", phase: f.title || "Phase log", take: "Radio", note: "Note", hunt: "Hunt" };
  shell.rowsTitle.textContent = titles[f.screen] ?? "Rows";
  shell.rowsList.replaceChildren();
  for (const row of f.rows) {
    const item = row.selectable ? button("", "foxrow") : el("div", "foxrow");
    item.dataset.selected = row.selected ? "true" : "false";
    item.dataset.label = row.label;
    const left = el("div", "grow");
    left.append(el("div", "lbl", row.label));
    if (row.value) left.append(el("div", "val", row.value));
    item.append(left);
    if (row.selectable && item instanceof HTMLButtonElement) {
      const act = row.kind === "choice" ? "Change" : row.kind === "action" ? "Open" : "Select";
      item.dataset.foxRow = String(row.index);
      item.disabled = foxBusy;
      item.setAttribute("aria-label", `${act} ${row.label}${row.value ? ": " + row.value : ""}`);
      item.append(icon("chevron"));
      item.addEventListener("click", () => void foxTapRow(row.index));
    }
    shell.rowsList.append(item);
  }
}

function foxCalView(): void {
  if (!foxShell) return;
  const f = foxData;
  const shell = foxShell;
  const isCal = !!f && f.active && f.screen === "cal";
  shell.calCard.classList.toggle("hidden", !isCal);
  if (!f || !isCal) return;
  const fl = f.fields;
  const phase = fl.cal || "";
  const mode = fl.cal_mode || "Quick";
  const done = ["Rough", "Usable", "Good", "Failed"].includes(phase);
  const failed = phase === "Failed" || (!!fl.cal_why && fl.cal_why !== "none");
  const row = (label: string) => f.rows.find((r) => r.label.toLowerCase() === label.toLowerCase())?.value ?? "";
  shell.calActions.replaceChildren();
  const add = (label: string, keys: string[], cls = "", iconName = "", iconCls = "") => {
    const b = foxActionButton(label, keys, cls, "", iconName, iconCls);
    b.dataset.foxCal = keys.join(",");
    shell.calActions.append(b);
  };
  if (phase === "Ready") {
    add(`Quick${mode === "Quick" ? " (selected)" : ""}`, ["LEFT"]);
    add(`Full${mode === "Full" ? " (selected)" : ""}`, ["RIGHT"]);
    add("Start aiming", ["OK"], "primary", "play");
    add("Cancel", ["BACK"], "danger", "x");
  } else if (phase === "Turning") {
    add("Finish now", ["OK"], "primary", "check");
    add("Cancel", ["BACK"], "danger", "x");
  } else if (done) {
    if (failed) {
      add("Retry", ["OK"], "primary", "refresh");
      add("Close", ["BACK"], "", "x");
    } else {
      add("Use and hunt", ["OK"], "primary", "check");
      add("Close", ["BACK"], "", "x");
    }
  } else {
    add("Back", ["BACK"], "", "chevron", "r180");
  }
  shell.calInfo.replaceChildren();
  const addDef = (k: string, v: string) => {
    if (!v) return;
    shell.calInfo.append(el("dt", "", k), el("dd", "", v));
  };
  addDef("Mode", mode);
  addDef("Phase", phase + (failed && fl.cal_why && fl.cal_why !== "none" ? `: ${fl.cal_why}` : ""));
  addDef("Now", row("Now") || (fl.cal_hint && fl.cal_hint !== "none" ? fl.cal_hint : ""));
  addDef("Next", row("Next") || "");
  addDef("Progress", row("Progress") || `${fl.cal_progress || "0"}%`);
  addDef("Verdict", row("Verdict") || phase);
  addDef("Level", fl.level_db && fl.level_db !== "--" ? `${fl.level_db} dBm` : "--");
  addDef("Saved better kept", fl.cal_kept === "1" ? "yes, the saved calibration stays" : "");
  for (const k of ["Repeat", "Spread", "Front/back", "Scatter"]) {
    const v = row(k);
    if (v) addDef(k, v);
  }
  const hint = fl.cal_hint && fl.cal_hint !== "none" ? fl.cal_hint : "";
  if (hint && hint !== row("Now")) addDef("Hint", hint);
}

function foxSetupView(): void {
  if (!foxShell) return;
  const shell = foxShell;
  const f = foxData;
  const setup = f?.setup ?? { profile: "Default", width: 10, freq_mhz: 0 };
  if (document.activeElement !== shell.setupWidth) shell.setupWidth.value = String(setup.width || 10);
  if (document.activeElement !== shell.setupProfile) shell.setupProfile.value = setup.profile || "Default";
  if (document.activeElement !== shell.setupFreq) shell.setupFreq.value = String(setup.freq_mhz ?? 0);
  shell.savedList.replaceChildren();
  const cals = f?.cal_files ?? [];
  const currentProfile = setup.profile === "2" ? 2 : setup.profile === "3" ? 3 : 1;
  for (const c of cals) {
    const item = el("div", "item" + (c.profile === currentProfile ? " current" : ""));
    const name = c.profile === 1 ? "Profile 1 (Default)" : `Profile ${c.profile}`;
    const title = el("b", "", `${name}${c.profile === currentProfile ? " (current)" : ""}`);
    item.append(title);
    if (!c.exists) item.append(el("div", "muted", "Not learned yet."));
    else if (!c.ok) item.append(el("div", "msg", `Unreadable: ${c.error || "bad file"}`));
    else item.append(el("div", "small", `${c.mode_label}, ${c.grade_label} | ${c.freq_mhz} MHz | cover ${c.cover.toFixed(0)}% | repeat err ${c.xerr.toFixed(1)} deg | split ${c.split.toFixed(1)} dB | spread ${c.discr.toFixed(1)} dB | front/back ${c.fb.toFixed(1)} dB`));
    shell.savedList.append(item);
  }
  const toggle = document.getElementById("fox-toggle-width") as HTMLButtonElement | null;
  if (toggle) toggle.disabled = foxBusy || !(f && f.active) || f.screen === "cal" || f.screen === "phase";
}

function renderFoxView(): void {
  if (!foxShell) return;
  const shell = foxShell;
  const f = foxData;
  const active = !!f && f.active;
  drawFoxCanvas(shell.canvas, f, foxInstalled, foxError);
  shell.statusTitle.textContent = !foxInstalled ? "Fox Hunt is not installed" : !f ? "Checking Fox Hunt" : !f.active ? "Fox Hunt is not open" :
    `${f.title || f.screen || "Fox Hunt"}`;
  const notes: string[] = [];
  if (foxError) notes.push(foxError);
  if (f && f.note) notes.push(f.note);
  if (f && f.valid && !f.req_match) notes.push("Waiting for the goggles to answer the state request.");
  if (f && !f.active && f.valid && f.open && f.app !== "foxhunt") notes.push(`Another app has the screen: ${f.app}`);
  shell.statusNote.textContent = notes.join(" ");
  shell.statusNote.classList.toggle("bad", !!(foxError || (f && f.note_failed)));
  shell.actions.replaceChildren();
  if (!foxInstalled) {
    shell.actions.append(el("p", "muted small node", "Fox Hunt is not installed on the goggles. Install it from the web app or marketplace."));
  } else if (!active) {
    const b = labelButton("Open Fox Hunt", "play", "primary", () => void foxLaunch());
    b.id = "fox-launch";
    b.disabled = foxBusy;
    shell.actions.append(b);
  } else if (f) {
    const add = (label: string, keys: string[], cls = "", confirmMsg = "", iconName = "", iconCls = "") => {
      const b = foxActionButton(label, keys, cls, confirmMsg, iconName, iconCls);
      b.dataset.foxAction = keys.join(",");
      shell.actions.append(b);
    };
    if (f.screen === "hunt") {
      add("Mark", ["UP"], "", "", "chevron", "r270");
      add("Re-zero", ["DOWN"], "", "", "chevron", "r90");
      add("Panel", ["OK"], "", "", "check");
      const lb = foxActionButton("Learn antennas", ["OK", "DOWN", "DOWN", "OK"], "primary", "", "antenna");
      lb.id = "fox-learn";
      lb.disabled = foxBusy;
      shell.actions.append(lb);
      const close = foxActionButton("Close", ["BACK"], "danger", "Close Fox Hunt on the goggles? The radio goes back.", "x");
      close.title = "Close Fox Hunt on the goggles";
      shell.actions.append(close);
    } else if (f.screen === "pick") {
      add("Back", ["BACK"], "", "", "chevron", "r180");
    } else if (f.screen === "panel") {
      const b = labelButton("Learn antennas", "antenna", "primary", () => void foxLearn());
      b.disabled = foxBusy;
      b.id = "fox-learn";
      shell.actions.append(b);
      add("Close panel", ["BACK"], "", "", "chevron", "r180");
    } else if (f.screen === "cal") {
      add("Back / cancel", ["BACK"], "", "", "chevron", "r180");
    } else if (f.screen === "take" || f.screen === "note") {
      add("OK", ["OK"], "primary", "", "check");
      add("Back", ["BACK"], "", "", "chevron", "r180");
    } else if (f.screen === "phase") {
      add("Back", ["BACK"], "", "", "chevron", "r180");
    } else {
      add("Back", ["BACK"], "", "", "chevron", "r180");
    }
    if (f.modal) {
      add("OK", ["OK"], "primary", "", "check");
      add("Back", ["BACK"], "", "", "chevron", "r180");
    }
  }
  setDisabled(shell.actions, foxBusy);
  // modal
  if (f && f.active && f.modal) {
    shell.modalCard.classList.remove("hidden");
    shell.modalTitle.textContent = f.modal.title || f.modal.kind;
    shell.modalText.textContent = f.modal.text || "";
    shell.modalActions.replaceChildren(
      foxActionButton("OK", ["OK"], "primary", "", "check"),
      foxActionButton("Back", ["BACK"], "", "", "chevron", "r180"),
    );
  } else shell.modalCard.classList.add("hidden");
  foxRowsView();
  foxCalView();
  foxSetupView();
  // live fields
  if (f && f.valid) {
    shell.fieldsCard.classList.remove("hidden");
    const all = Object.entries(f.fields);
    shell.fieldsTitle.textContent = "Live state";
    shell.fieldsList.replaceChildren();
    if (!all.length) shell.fieldsList.append(el("dt", "", "No fields"), el("dd", "", "Wait for the next report."));
    for (const [k, v] of all) {
      shell.fieldsList.append(el("dt", "", foxLabel(k)), el("dd", "mono", v || "--"));
    }
  } else {
    shell.fieldsCard.classList.add("hidden");
  }
  setDisabled(shell.keys, foxBusy || !active);
}

async function loadConfig(): Promise<void> {
  if (configLoading) return;
  configLoading = true;
  const r = await api("/control/api/config");
  configLoading = false;
  if (r.status === 401) { showLogin("Session ended. Enter the PIN again."); return; }
  if (!r.ok || !r.data) {
    configLoaded = false;
    renderSettingsError(errorText(r, "Cannot load settings."));
    return;
  }
  config = r.data as unknown as ConfigData;
  configLoaded = true;
  renderSettings();
}

function renderSettingsError(text: string): void {
  viewSettings.replaceChildren();
  const card = el("div", "card");
  card.append(el("div", "msg", text));
  card.append(labelButton("Try again", "refresh", "btn-sm", () => void loadConfig()));
  viewSettings.append(card);
}

function fieldValue(ctrl: HTMLInputElement | HTMLSelectElement, field: ConfigField): string {
  if (field.type === "bool") return (ctrl as HTMLInputElement).checked ? "1" : "0";
  return ctrl.value;
}

function updateWhen(card: HTMLElement, mod: ModConfig): void {
  for (const field of mod.fields) {
    if (!field.when) continue;
    const row = card.querySelector<HTMLElement>(`.field[data-key="${CSS.escape(field.key)}"]`);
    if (!row) continue;
    let show = true;
    for (const [ref, allowed] of Object.entries(field.when)) {
      const refField = mod.fields.find((f) => f.key === ref);
      if (!refField) continue;
      const refRow = card.querySelector<HTMLElement>(`.field[data-key="${CSS.escape(ref)}"]`);
      const ctrl = refRow?.querySelector<HTMLInputElement | HTMLSelectElement>("[data-control]");
      const cur = ctrl ? fieldValue(ctrl, refField) : String(refField.value ?? "");
      if (!allowed.includes(cur)) show = false;
    }
    row.hidden = !show;
  }
}

function renderSettings(): void {
  viewSettings.replaceChildren();
  const toolbar = el("div", "toolbar");
  toolbar.append(el("span", "muted small", "Changes apply when you press Save."));
  toolbar.append(labelButton("Refresh", "refresh", "btn-sm", () => void loadConfig()));
  viewSettings.append(toolbar);
  if (settingsNotice) viewSettings.append(el("div", "msg ok node", settingsNotice));

  if (configLoading && !config) {
    const loading = el("div", "card");
    loading.append(el("p", "muted small node", "Loading settings..."));
    viewSettings.append(loading);
    return;
  }
  if (!config) return;
  if (!config.mods.length) {
    const none = el("div", "card");
    none.append(el("p", "muted small node", "No editable settings are installed."));
    viewSettings.append(none);
    return;
  }
  for (const mod of config.mods) {
    const card = el("details", "card fold");
    card.dataset.mod = mod.id;
    if (openMods.has(mod.id)) card.open = true;
    const summary = el("summary");
    summary.append(el("span", "", mod.name), icon("chevron", "chev"));
    card.append(summary);
    const foldBody = el("div", "foldbody");
    const savebar = el("div", "savebar");
    const save = labelButton("Save", "check", "primary btn-sm");
    savebar.append(save);
    foldBody.append(savebar);
    const fieldsWrap = el("div", "fields");
    const controls: { field: ConfigField; row: HTMLElement; ctrl: HTMLInputElement | HTMLSelectElement; initial: string }[] = [];
    for (const field of mod.fields) {
      const row = el("div", "field");
      row.dataset.key = field.key;
      row.dataset.type = field.type;
      const fh = el("div", "field-head");
      const lab = el("label", "", field.label);
      const cid = `f-${mod.id}-${field.key}`;
      lab.htmlFor = cid;
      fh.append(lab);
      fh.append(el("span", "tag", field.live ? "Live" : "Reload"));
      row.append(fh);
      let ctrl: HTMLInputElement | HTMLSelectElement;
      let initial = field.value ?? "";
      if (field.type === "bool") {
        const line = el("div", "checkline");
        const cb = el("input");
        cb.type = "checkbox";
        cb.id = cid;
        cb.dataset.control = "1";
        cb.checked = field.value === "1";
        initial = cb.checked ? "1" : "0";
        const cl = el("label", "", field.value === "1" ? "On" : "Off");
        cl.htmlFor = cid;
        cb.addEventListener("change", () => { cl.textContent = cb.checked ? "On" : "Off"; updateWhen(card, mod); });
        line.append(cb, cl);
        row.append(line);
        ctrl = cb;
      } else if (field.type === "enum") {
        const sel = el("select");
        sel.id = cid;
        sel.dataset.control = "1";
        for (const opt of field.options ?? []) {
          const o = el("option", "", opt);
          o.value = opt;
          sel.append(o);
        }
        sel.value = initial;
        sel.addEventListener("change", () => updateWhen(card, mod));
        row.append(sel);
        ctrl = sel;
      } else if (field.type === "int") {
        const inp = el("input");
        inp.type = "number";
        inp.id = cid;
        inp.dataset.control = "1";
        if (field.min !== undefined) inp.min = String(field.min);
        if (field.max !== undefined) inp.max = String(field.max);
        if (field.step !== undefined) inp.step = String(field.step);
        inp.value = initial;
        inp.inputMode = "numeric";
        row.append(inp);
        if (field.unit) row.append(el("div", "small muted", field.unit));
        ctrl = inp;
      } else if (field.type === "pin") {
        const inp = el("input");
        inp.type = "password";
        inp.id = cid;
        inp.dataset.control = "1";
        inp.inputMode = "numeric";
        inp.setAttribute("inputmode", "numeric");
        inp.setAttribute("pattern", "[0-9]*");
        inp.maxLength = field.digits ?? 4;
        inp.autocomplete = "off";
        inp.placeholder = `Leave empty to keep the current ${field.digits ?? 4}-digit PIN`;
        row.append(inp);
        row.append(el("div", "small muted", `${field.digits ?? 4} digits. Applies to new sign-ins.`));
        ctrl = inp;
        initial = "";
      } else if (field.secret) {
        const inp = el("input");
        inp.type = "password";
        inp.id = cid;
        inp.dataset.control = "1";
        inp.autocomplete = "off";
        inp.placeholder = field.set ? "Set. Leave empty to keep it" : "Not set. Enter a value to set it";
        row.append(inp);
        ctrl = inp;
        initial = "";
      } else {
        const inp = el("input");
        inp.type = "text";
        inp.id = cid;
        inp.dataset.control = "1";
        inp.autocomplete = "off";
        inp.spellcheck = false;
        inp.value = initial;
        row.append(inp);
        ctrl = inp;
      }
      row.addEventListener("change", () => updateWhen(card, mod));
      fieldsWrap.append(row);
      controls.push({ field, row, ctrl, initial });
    }
    foldBody.append(fieldsWrap);
    const msg = el("div", "msg");
    foldBody.append(msg);
    card.append(foldBody);
    card.addEventListener("toggle", () => {
      if (card.open) openMods.add(mod.id);
      else openMods.delete(mod.id);
    });
    save.addEventListener("click", async () => {
      msg.textContent = "";
      msg.classList.remove("ok");
      const updates: [string, string][] = [];
      for (const c of controls) {
        if (c.row.hidden) continue;
        if (c.field.secret || c.field.type === "pin") {
          const raw = (c.ctrl as HTMLInputElement).value;
          if (!raw) continue;
          if (c.field.type === "pin") {
            const digits = c.field.digits ?? 4;
            if (!new RegExp(`^\\d{${digits}}$`).test(raw)) {
              msg.textContent = `PIN must be ${digits} digits.`;
              return;
            }
          }
          updates.push([c.field.key, raw]);
        } else {
          const val = fieldValue(c.ctrl, c.field);
          if (val !== c.initial) updates.push([c.field.key, val]);
        }
      }
      if (!updates.length) {
        msg.textContent = "No changes.";
        return;
      }
      save.disabled = true;
      const body = ["mod=" + encodeURIComponent(mod.id), ...updates.map(([k, v]) => `${encodeURIComponent(k)}=${encodeURIComponent(v)}`), "apply=1"].join("&");
      const r = await api("/control/api/config", { method: "POST", body });
      save.disabled = false;
      if (r.status === 401) { showLogin("Session ended. Enter the PIN again."); return; }
      if (!r.ok) {
        msg.textContent = errorText(r, "Not saved.");
        return;
      }
      const reloading = r.data && r.data.reloading === true;
      const needed = r.data && r.data.reload_needed === true;
      settingsNotice = reloading ? "Saved. The goggles' UI is reloading to apply the change." :
        needed ? "Saved. Reload the goggles' UI to apply the change." : "Saved.";
      await loadConfig();
      renderSettings();
    });
    updateWhen(card, mod);
    viewSettings.append(card);
  }
}

loginBtn.addEventListener("click", () => void unlock());
pinEl.addEventListener("keydown", (e) => { if (e.key === "Enter") void unlock(); });
logoutBtn.addEventListener("click", async () => {
  await api("/control/api/logout", { method: "POST", body: "" });
  setToken("");
  current = null;
  config = null;
  configLoaded = false;
  controlBuilt = false;
  controlAppsSig = "";
  settingsNotice = "";
  openMods.clear();
  viewControl.replaceChildren();
  viewSettings.replaceChildren();
  viewInfo.replaceChildren();
  foxData = null;
  foxError = "";
  foxBusy = false;
  foxShell = null;
  viewFox.replaceChildren();
  showLogin();
});
for (const b of tabButtons) b.addEventListener("click", () => selectTab(b.dataset.tab as Tab));
document.addEventListener("visibilitychange", () => {
  if (document.visibilityState === "visible" && appShown && !pollBusy) {
    pollBusy = true;
    void loadState().then((r) => {
      if (r === "auth") showLogin("Session ended. Enter the PIN again.");
    }).finally(() => { pollBusy = false; });
  }
});

void (async () => {
  startPolling();
  startFoxPolling();
  if (token) {
    const r = await loadState();
    if (r === "ok") return;
    if (r === "auth") setToken("");
  }
  const cookieTry = await loadState();
  if (cookieTry === "ok") return;
  showLogin();
})();
