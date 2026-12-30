import type { KeyName } from "#core/input.ts";

/** What the page has to know of the Network and Screen Cast mods, which live in repositories of their own. */
export const NETWORK_MOD = "network";
/** Screen Cast's `http_port` when the portal does not name one. */
export const CAST_HTTP_PORT = 47802;
/** How long the portal remembers a browser, and the first Network version that does. */
export const REMEMBER_DAYS = 30, REMEMBER_SINCE = "0.5.9";

export interface RemoteState {
  /** this browser's token is a remembered one (older portals leave it out: false) */
  remembered: boolean;
  battery: { soc: number } | null;
  screencast: { network: boolean; running: boolean; http_port: number | null };
  network: { up: boolean; address: string };
  apps: { id: string; label: string }[];
}

export type RemoteFieldType = "bool" | "enum" | "int" | "string" | "pin";

export interface RemoteConfigField {
  key: string;
  type: RemoteFieldType;
  label: string;
  live: boolean;
  secret?: boolean;
  digits?: number;
  options?: string[];
  min?: number;
  max?: number;
  step?: number;
  unit?: string;
  value?: string;
  set?: boolean;
  when?: Record<string, string[]>;
}

export interface RemoteConfigMod {
  id: string;
  name: string;
  fields: RemoteConfigField[];
}

export interface RemoteConfig {
  pin_digits: number;
  mods: RemoteConfigMod[];
}

export interface RemoteConfigSet {
  reload_needed: boolean;
  reloading: boolean;
  changed: string[];
}

const FIELD_TYPES: readonly RemoteFieldType[] = ["bool", "enum", "int", "string", "pin"];

function isRecord(value: unknown): value is Record<string, unknown> {
  return value !== null && typeof value === "object" && !Array.isArray(value);
}

function isApp(value: unknown): value is RemoteState["apps"][number] {
  return isRecord(value) && typeof value.id === "string" && typeof value.label === "string";
}

function isBattery(value: unknown): value is RemoteState["battery"] {
  return value === null || (isRecord(value) && typeof value.soc === "number");
}

function isPort(value: unknown): value is number {
  return typeof value === "number" && Number.isSafeInteger(value) && value >= 1 && value <= 65535;
}

function unknownConfig(): never {
  throw new Error("Unknown settings response. Open the goggle GUI.");
}

function parseConfigField(value: unknown, mod: string): RemoteConfigField {
  if (!isRecord(value) ||
      typeof value.key !== "string" || !value.key ||
      typeof value.label !== "string" ||
      typeof value.type !== "string" || !FIELD_TYPES.includes(value.type as RemoteFieldType) ||
      typeof value.live !== "boolean")
    return unknownConfig();
  const type = value.type as RemoteFieldType;
  const field: RemoteConfigField = { key: value.key, type, label: value.label, live: value.live };
  if (value.secret !== undefined) {
    if (typeof value.secret !== "boolean") return unknownConfig();
    field.secret = value.secret;
  }
  if (value.type === "pin") field.secret = true;
  const hidden = field.secret === true;
  if (value.value !== undefined) {
    if (typeof value.value !== "string" || hidden) return unknownConfig();
    field.value = value.value;
  } else if (!hidden) return unknownConfig();
  if (value.set !== undefined) {
    if (typeof value.set !== "boolean" || !hidden || type !== "string") return unknownConfig();
    field.set = value.set;
  }
  if (hidden && type === "string" && field.set === undefined) return unknownConfig();
  if (value.digits !== undefined) {
    if (typeof value.digits !== "number" || !Number.isSafeInteger(value.digits) || value.digits < 1 || value.digits > 32) return unknownConfig();
    field.digits = value.digits;
  }
  if (type === "pin" && field.digits === undefined) return unknownConfig();
  if (value.options !== undefined) {
    if (!Array.isArray(value.options) || !value.options.length || value.options.some((o) => typeof o !== "string")) return unknownConfig();
    field.options = value.options as string[];
  }
  if (type === "enum" && (!field.options || (field.value !== undefined && !field.options.includes(field.value)))) return unknownConfig();
  for (const key of ["min", "max", "step"] as const) {
    if (value[key] === undefined) continue;
    if (typeof value[key] !== "number" || !Number.isFinite(value[key])) return unknownConfig();
    field[key] = value[key] as number;
  }
  if (type === "int" && (field.min === undefined || field.max === undefined || field.step === undefined || field.step <= 0 || field.min > field.max))
    return unknownConfig();
  if (value.unit !== undefined) {
    if (typeof value.unit !== "string") return unknownConfig();
    field.unit = value.unit;
  }
  if (value.when !== undefined) {
    if (!isRecord(value.when)) return unknownConfig();
    const when: Record<string, string[]> = {};
    for (const [key, allowed] of Object.entries(value.when)) {
      if (!Array.isArray(allowed) || allowed.some((item) => typeof item !== "string")) return unknownConfig();
      when[key] = allowed as string[];
    }
    field.when = when;
  }
  if (mod.length > 32 || field.key.length > 64) return unknownConfig();
  return field;
}

function parseConfigMod(value: unknown): RemoteConfigMod {
  if (!isRecord(value) || typeof value.id !== "string" || typeof value.name !== "string" || !Array.isArray(value.fields))
    return unknownConfig();
  const fields: RemoteConfigField[] = [];
  const keys = new Set<string>();
  for (const raw of value.fields) {
    const field = parseConfigField(raw, value.id);
    if (keys.has(field.key)) return unknownConfig();
    keys.add(field.key);
    fields.push(field);
  }
  return { id: value.id, name: value.name, fields };
}

function parseConfig(data: Record<string, unknown>): RemoteConfig {
  if (typeof data.pin_digits !== "number" || !Number.isSafeInteger(data.pin_digits) || data.pin_digits < 1 || data.pin_digits > 32 ||
      !Array.isArray(data.mods))
    return unknownConfig();
  const mods: RemoteConfigMod[] = [];
  const ids = new Set<string>();
  for (const raw of data.mods) {
    const mod = parseConfigMod(raw);
    if (ids.has(mod.id)) return unknownConfig();
    ids.add(mod.id);
    mods.push(mod);
  }
  return { pin_digits: data.pin_digits, mods };
}

function parseConfigSet(data: Record<string, unknown>): RemoteConfigSet {
  if (typeof data.reload_needed !== "boolean" || typeof data.reloading !== "boolean" ||
      !Array.isArray(data.changed) || data.changed.some((item) => typeof item !== "string"))
    return unknownConfig();
  return { reload_needed: data.reload_needed, reloading: data.reloading, changed: data.changed as string[] };
}

export interface RemoteLogin {
  /** the portal kept this browser (its token lasts days); an older or full portal answers false */
  remembered: boolean;
  days: number;
  token: string;
}

export class NetworkRemote {
  private token = "";
  private kept = false;
  private readonly base: string;
  private readonly fetcher: typeof fetch;

  constructor(base: string, fetcher = fetch) {
    this.base = base;
    this.fetcher = (input, init) => fetcher(input, init);
  }

  get connected() {
    return !!this.token;
  }

  /** The token of a remembered browser, or "" for a session that ends with this page. */
  get remembered() {
    return this.kept ? this.token : "";
  }

  /** Continue with a token the portal gave this browser before; state() says whether it still counts. */
  adopt(token: string) {
    this.token = token;
    this.kept = true;
  }

  private async request(path: string, fields?: Record<string, string>) {
    if (path !== "login" && !this.token) throw new Error("Enter the control PIN again.");
    const headers = new Headers();
    if (fields) headers.set("X-Tinkerglass-Control", "1");
    if (this.token) headers.set("X-Tinkerglass-Control-Token", this.token);
    const init: RequestInit & { targetAddressSpace: "local" } = {
      method: fields ? "POST" : "GET",
      body: fields ? new URLSearchParams(fields) : undefined,
      headers,
      targetAddressSpace: "local",
      credentials: "omit",
      redirect: "error",
      cache: "no-store",
      referrerPolicy: "no-referrer",
      signal: AbortSignal.timeout(5000),
    };
    const res = await this.fetcher(`${this.base}/control/api/${path}`, init);
    if (res.status === 401) {
      this.token = "";
      this.kept = false;
    }
    const data: unknown = await res.json();
    if (!res.ok || !isRecord(data) || data.ok !== true) {
      const message = isRecord(data) && typeof data.error === "string" ? data.error : "";
      throw new Error(message || `Goggles returned ${res.status}`);
    }
    return data;
  }

  /** remember: ask the portal to keep this browser, so the PIN is not asked for again for days */
  async login(pin: string, o: { remember?: boolean; label?: string } = {}): Promise<RemoteLogin> {
    const fields: Record<string, string> = { pin, token: "1" };
    if (o.remember) {
      fields.remember = "1";
      if (o.label) fields.label = o.label;
    }
    const data = await this.request("login", fields);
    if (typeof data.token !== "string" || !data.token) throw new Error("Token login unavailable. Open the goggle GUI.");
    this.token = data.token;
    this.kept = data.remembered === true;
    return { remembered: this.kept, days: typeof data.days === "number" ? data.days : 0, token: data.token };
  }

  async state(): Promise<RemoteState> {
    const { apps, battery, screencast, network, remembered } = await this.request("state");
    if (
      !Array.isArray(apps) ||
      !apps.every(isApp) ||
      new Set(apps.map((app) => app.id)).size !== apps.length ||
      !isBattery(battery) ||
      !isRecord(screencast) ||
      typeof screencast.running !== "boolean" ||
      typeof screencast.network !== "boolean" ||
      (screencast.http_port !== undefined && !isPort(screencast.http_port))
    ) {
      throw new Error("Unknown status. Open the goggle GUI.");
    }
    let link = { up: false, address: "" };
    if (network !== undefined) {
      if (!isRecord(network) || typeof network.up !== "boolean" || typeof network.address !== "string")
        throw new Error("Unknown status. Open the goggle GUI.");
      link = { up: network.up, address: network.address };
    }
    return {
      remembered: remembered === true,
      apps,
      battery,
      screencast: {
        running: screencast.running,
        network: screencast.network,
        http_port: screencast.http_port === undefined ? null : screencast.http_port,
      },
      network: link,
    };
  }

  async config(): Promise<RemoteConfig> {
    return parseConfig(await this.request("config"));
  }

  async setConfig(mod: string, values: Record<string, string>, apply = true): Promise<RemoteConfigSet> {
    if (!/^[a-z][a-z0-9_]{0,31}$/.test(mod)) throw new Error("Invalid mod.");
    if (!Object.keys(values).length) throw new Error("No settings to save.");
    if (Object.values(values).some((value) => typeof value !== "string")) throw new Error("Invalid setting value.");
    return parseConfigSet(await this.request("config", { ...values, mod, apply: apply ? "1" : "0" }));
  }

  async screencast(state: "on" | "off"): Promise<void> {
    await this.request("action", { action: "screencast", state });
  }

  key(key: KeyName) {
    return this.request("action", { action: "key", key });
  }
  launch(entry: string) {
    return this.request("action", { action: "launch", entry });
  }

  /** Sign out: the portal forgets this browser's token, remembered or not. */
  async logout() {
    if (!this.token) return;
    await this.request("logout", {});
    this.token = "";
    this.kept = false;
  }

  /** Leave without signing out: a remembered token stays valid for the next visit, a session token is ended. */
  async release() {
    if (this.kept) {
      this.token = "";
      this.kept = false;
      return;
    }
    await this.logout();
  }
}
