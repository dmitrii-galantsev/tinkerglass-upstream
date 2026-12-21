// The goggles' PIN-guarded web GUI, served from the portal on port 80. It is one static page
// for iOS Safari, the captive-portal webview and PC browsers: cookie sessions (a browser that is
// remembered keeps its 30-day token in a cookie, and in storage for webviews that drop cookies), a responsive touch layout, the existing Screen Cast
// viewer in an iframe for live video (its own WebCodecs or fMP4/ManagedMediaSource path), the
// shared settings schema for every installed mod and bounded control actions.

interface BatteryState { soc: number; charging: boolean; temp_c10: number }
interface NetworkState { up: boolean; mode: string; address: string; ssid: string; portal: string; band: string; country: string }
interface CastState { running: boolean; network: boolean; value: string; detail: string; tone: string; http_port: number }
interface AppEntry { id: string; label: string }
interface DeviceEntry { id: string; label: string; hosted: boolean; current: boolean; idle_s: number }
interface State {
  ok: boolean; pin_digits: number; remembered: boolean; version: string; id: string; hostname: string; battery: BatteryState | null;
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
type Tab = "live" | "control" | "settings" | "info";
type LoadResult = "ok" | "auth" | "error";

const byId = <T extends HTMLElement>(id: string) => document.getElementById(id) as T;
const loginEl = byId<HTMLElement>("login");
const appEl = byId<HTMLElement>("app");
const pinEl = byId<HTMLInputElement>("pin");
const loginBtn = byId<HTMLButtonElement>("loginbtn");
const loginMsg = byId<HTMLDivElement>("loginmsg");
const loginNote = byId<HTMLParagraphElement>("login-note");
const rememberEl = byId<HTMLInputElement>("remember");
const chipsEl = byId<HTMLDivElement>("chips");
const logoutBtn = byId<HTMLButtonElement>("logout");
const toastEl = byId<HTMLDivElement>("toast");
const viewLive = byId<HTMLDivElement>("view-live");
const viewControl = byId<HTMLDivElement>("view-control");
const viewSettings = byId<HTMLDivElement>("view-settings");
const viewInfo = byId<HTMLDivElement>("view-info");
const tabButtons = Array.from(document.querySelectorAll<HTMLButtonElement>("nav.tabs button[data-tab]"));

const TOKEN_KEY = "tgctl_token";
let tokenKey = TOKEN_KEY;
let token = "";
let tokenReady: Promise<void> | null = null;
let devices: DeviceEntry[] | null = null;
let devicesDays = 30;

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

/** Two goggles can answer the same name (tinkerglass.local) and so share its storage. Read the public id before choosing a token key;
 * the legacy unnamed key is used only after a valid services answer explicitly reports no id. */
function identifyToken(): Promise<void> {
  if (tokenReady) return tokenReady;
  tokenReady = (async () => {
    let id = "";
    try {
      const r = await fetch("/api/services", { credentials: "same-origin", cache: "no-store" });
      if (!r.ok) throw new Error("identification failed");
      const data = await r.json() as Record<string, unknown>;
      if (data.name !== "tinkerglass" || (data.id !== undefined &&
          (typeof data.id !== "string" || !/^[a-z0-9]{0,16}$/.test(data.id)))) throw new Error("identification failed");
      if (typeof data.id === "string") id = data.id;
    } catch {
      tokenReady = null;
      token = "";
      throw new Error("Cannot identify the goggles. Try again.");
    }
    tokenKey = id ? `${TOKEN_KEY}-${id}` : TOKEN_KEY;
    try { token = localStorage.getItem(tokenKey) ?? ""; } catch { token = ""; }
  })();
  return tokenReady;
}

function setToken(v: string): void {
  token = v;
  try {
    if (v) localStorage.setItem(tokenKey, v);
    else localStorage.removeItem(tokenKey);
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

/** "Chrome on Linux": what the list of remembered browsers shows for this one */
function browserLabel(): string {
  const ua = navigator.userAgent;
  const browser = /Edg\//.test(ua) ? "Edge" : /Firefox\//.test(ua) ? "Firefox" : /Chrome\/|CriOS\//.test(ua) ? "Chrome" : /Safari\//.test(ua) ? "Safari" : "Browser";
  const os = /iPhone|iPad|iPod/.test(ua) ? "iOS" : /Android/.test(ua) ? "Android" : /Windows/.test(ua) ? "Windows" : /Mac OS X/.test(ua) ? "macOS" : /Linux/.test(ua) ? "Linux" : "";
  return os ? `${browser} on ${os}` : browser;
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
  try { await identifyToken(); } catch (e) {
    loginMsg.textContent = e instanceof Error ? e.message : "Cannot identify the goggles. Try again.";
    return;
  }
  setToken("");
  const keep = rememberEl.checked ? `&remember=1&label=${encodeURIComponent(browserLabel())}` : "";
  const normal = await api("/control/api/login", { method: "POST", body: `pin=${encodeURIComponent(pin)}${keep}` });
  if (!normal.ok) {
    pinEl.value = "";
    loginMsg.textContent = errorText(normal, "Not accepted.");
    return;
  }
  let res = await loadState();
  if (res === "auth") {
    // Some captive webviews do not store cookies for same-origin fetch requests. Ask for a
    // session token and send it in a header instead.
    const fallback = await api("/control/api/login", { method: "POST", body: `pin=${encodeURIComponent(pin)}&token=1${keep}` });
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
  const sections: [Tab, HTMLElement][] = [["control", viewControl], ["settings", viewSettings], ["info", viewInfo]];
  for (const [name, node] of sections) node.classList.toggle("hidden", name !== activeTab);
  for (const b of tabButtons) b.setAttribute("aria-selected", b.dataset.tab === activeTab ? "true" : "false");
  appEl.dataset.tab = activeTab;
  renderLive();
}

function selectTab(t: Tab): void {
  activeTab = t;
  updateTabs();
  if (t === "control") renderControl();
  else if (t === "settings") { renderSettings(); if (!configLoaded && !configLoading) void loadConfig(); }
  else if (t === "info") { renderInfo(); void loadDevices(); }
}

function renderShell(): void {
  renderChips();
  updateTabs();
  if (activeTab === "control") renderControl();
  else if (activeTab === "info") renderInfo();
}

function renderLive(): void {
  if (!current) return;
  const s = current.screencast;
  const { address, up } = current.network;
  const live = s.running && s.network && up && /^\d{1,3}(?:\.\d{1,3}){3}$/.test(address);
  viewLive.classList.toggle("hidden", activeTab !== "live");
  const sig = live ? `http://${address}:${s.http_port}/` : `${s.running}|${s.network}|${up}`;
  if (sig === liveSig && viewLive.firstChild) {
    if (liveDetailEl) liveDetailEl.textContent = s.detail || s.value || "";
    return;
  }
  liveSig = sig;
  viewLive.replaceChildren();
  liveDetailEl = null;
  // the picture and, beside or under it, the stream's buttons and the key pad: one screen, no tab switch
  const stage = el("div", "stage");
  const pic = el("div", "card stage-pic");
  const side = el("div", "stage-side");
  if (live) {
    const wrap = el("div", "frame-wrap");
    const frame = el("iframe");
    frame.src = sig;
    frame.title = "Screen Cast live view";
    frame.setAttribute("sandbox", "allow-scripts allow-same-origin");
    frame.setAttribute("allow", "autoplay; fullscreen");
    frame.setAttribute("allowfullscreen", "");
    frame.setAttribute("referrerpolicy", "no-referrer");
    wrap.append(frame);
    pic.append(wrap);
    const bar = el("div", "card livebar");
    liveDetailEl = el("span", "muted small detail", s.detail || s.value || "Live over the network");
    const stop = labelButton("Stop", "stop", "danger", () => void act("screencast", "state=off"));
    stop.setAttribute("aria-label", "Stop Screen Cast");
    const restart = labelButton("Restart", "refresh", "", async () => {
      await act("screencast", "state=off");
      await new Promise((ok) => window.setTimeout(ok, 1800));
      await act("screencast", "state=on");
    });
    restart.title = "Stop and restart Screen Cast";
    restart.setAttribute("aria-label", "Restart Screen Cast");
    for (const b of [stop, restart]) {
      // a phone on its side keeps only the icons
      b.classList.add("lbl-btn");
      const txt = el("span", "txt", b.lastChild?.textContent ?? "");
      b.lastChild?.replaceWith(txt);
    }
    bar.append(liveDetailEl, stop, restart);
    side.append(bar);
  } else if (s.running) {
    pic.classList.add("msgcard");
    pic.append(el("p", "muted node", s.network ? "Network link lost. Check Network on the goggles." :
      "Screen Cast is running, but not on the network link. Stop it, then start it on the network to watch here."));
    liveDetailEl = el("p", "small mono muted node", s.value || s.detail || "");
    pic.append(liveDetailEl);
    const stop = labelButton("Stop Screen Cast", "stop", "danger", () => void act("screencast", "state=off"));
    pic.append(stop);
  } else {
    pic.classList.add("msgcard");
    pic.append(el("p", "muted node", current.network.up
      ? "Screen Cast is off. Start it on the network link to watch the goggles here."
      : "The network link is off. Start the Network switch on the goggles first."));
    const start = labelButton("Start Screen Cast", "play", "primary", () => void act("screencast", "state=on"));
    start.disabled = !current.network.up;
    pic.append(start);
  }
  side.append(buildPad());
  stage.append(pic, side);
  viewLive.append(stage);
}

/** The goggles' keys: a direction pad, OK and Back. */
function buildPad(): HTMLElement {
  const padCard = el("div", "card padcard");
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
  return padCard;
}

function renderControl(): void {
  if (!controlBuilt) {
    controlBuilt = true;
    viewControl.replaceChildren();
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
  renderDevices();
}

function idleText(s: number): string {
  if (s < 0) return "";
  if (s < 90) return "just now";
  if (s < 5400) return `${Math.round(s / 60)} min ago`;
  if (s < 172800) return `${Math.round(s / 3600)} h ago`;
  return `${Math.round(s / 86400)} days ago`;
}

async function loadDevices(): Promise<void> {
  const r = await api("/control/api/devices");
  if (r.status === 401) { showLogin("Session ended. Enter the PIN again."); return; }
  if (!r.ok || !r.data) return;
  devices = (r.data.devices as DeviceEntry[]) ?? [];
  devicesDays = typeof r.data.days === "number" ? r.data.days : devicesDays;
  if (activeTab === "info") renderInfo();
}

async function forget(which: string): Promise<void> {
  const r = await api("/control/api/devices", { method: "POST", body: `revoke=${encodeURIComponent(which)}` });
  if (r.status === 401) { showLogin("Session ended. Enter the PIN again."); return; }
  if (!r.ok) { toast(errorText(r, "Not done."), true); return; }
  toast("Forgotten.");
  const own = which === "all" || devices?.some((d) => d.id === which && d.current);
  if (own) { setToken(""); showLogin("Browser forgotten. Enter the PIN again."); return; }
  await loadDevices();
}

function renderDevices(): void {
  const card = el("div", "card");
  card.append(el("h2", "", "Remembered browsers"));
  if (current && !current.remembered)
    card.append(el("p", "muted small node", "This browser asked for the PIN this time. Tick Remember when you unlock to skip it for a while."));
  if (!devices) {
    card.append(el("p", "muted small node", "Loading..."));
    viewInfo.append(card);
    return;
  }
  if (!devices.length) card.append(el("p", "muted small node", "None."));
  for (const d of devices) {
    const row = el("div", "row between");
    const who = el("span", "grow", `${d.label || "Browser"}${d.hosted ? " (web app)" : ""}${d.current ? ", this one" : ""}`);
    const when = el("span", "muted small", idleText(d.idle_s));
    row.append(who, when, labelButton("Forget", "lock", "btn-sm", () => { void forget(d.id); }));
    card.append(row);
  }
  card.append(el("p", "muted small node", `A browser stays signed in for ${devicesDays} days after its last use. Changing the control PIN signs all of them out.`));
  if (devices.length) card.append(labelButton("Forget all", "lock", "danger btn-sm", () => { if (window.confirm("Forget every remembered browser?")) void forget("all"); }));
  viewInfo.append(card);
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
  const r = await api("/control/api/logout", { method: "POST", body: "" });
  if (!r.ok) { toast(errorText(r, "Not signed out. Try again."), true); return; }
  setToken("");
  current = null;
  devices = null;
  config = null;
  configLoaded = false;
  controlBuilt = false;
  controlAppsSig = "";
  settingsNotice = "";
  openMods.clear();
  viewControl.replaceChildren();
  viewSettings.replaceChildren();
  viewInfo.replaceChildren();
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
  try { await identifyToken(); } catch (e) {
    showLogin(e instanceof Error ? e.message : "Cannot identify the goggles. Try again.");
    return;
  }
  if (token) {
    const r = await loadState();
    if (r === "ok") return;
    if (r === "auth") setToken("");
  }
  const cookieTry = await loadState();
  if (cookieTry === "ok") return;
  showLogin();
})();
