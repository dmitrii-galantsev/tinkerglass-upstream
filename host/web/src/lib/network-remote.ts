import type { KeyName } from "#core/input.ts";

export interface RemoteState {
  battery: { soc: number } | null;
  screencast: { network: boolean; running: boolean; http_port: number | null };
  network: { up: boolean; address: string };
  apps: { id: string; label: string }[];
}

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

export class NetworkRemote {
  private token = "";
  private readonly base: string;
  private readonly fetcher: typeof fetch;

  constructor(base: string, fetcher = fetch) {
    this.base = base;
    this.fetcher = (input, init) => fetcher(input, init);
  }

  get connected() {
    return !!this.token;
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
    if (res.status === 401) this.token = "";
    const data: unknown = await res.json();
    if (!res.ok || !isRecord(data) || data.ok !== true) {
      const message = isRecord(data) && typeof data.error === "string" ? data.error : "";
      throw new Error(message || `Goggles returned ${res.status}`);
    }
    return data;
  }

  async login(pin: string) {
    const data = await this.request("login", { pin, token: "1" });
    if (typeof data.token !== "string" || !data.token) throw new Error("Token login unavailable. Open the goggle GUI.");
    this.token = data.token;
  }

  async state(): Promise<RemoteState> {
    const { apps, battery, screencast, network } = await this.request("state");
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

  key(key: KeyName) {
    return this.request("action", { action: "key", key });
  }
  launch(entry: string) {
    return this.request("action", { action: "launch", entry });
  }

  async logout() {
    if (!this.token) return;
    const result = this.request("logout", {});
    this.token = "";
    await result;
  }
}
