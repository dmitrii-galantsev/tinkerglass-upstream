import { readFileSync } from "node:fs";
import { homedir } from "node:os";
import { isAbsolute, join } from "node:path";
import { device } from "../../core/src/contract.ts";
import { githubModSource } from "../../core/src/mod/source.ts";
import { canonicalIp } from "./rate-limit.ts";

export interface Yank { source: string; tag?: string; reason?: string; }
export interface ProxyConfig {
  yanked: Yank[];
  refreshSeconds: number;
  maxArchiveBytes: number;
  uploadToken?: string;
  requestsPerMinute: number;
  trustedProxies: string[];
}

const object = (value: unknown): value is Record<string, unknown> =>
  !!value && typeof value === "object" && !Array.isArray(value);

function noUnknown(value: Record<string, unknown>, keys: string[], where: string) {
  for (const key of Object.keys(value)) if (!keys.includes(key)) throw new Error(`unknown ${where} key ${key}`);
}

export function defaultDir(env: Record<string, string | undefined>): string {
  const xdg = env.XDG_CACHE_HOME;
  const base = xdg && isAbsolute(xdg) ? xdg : join(env.HOME || homedir(), ".cache");
  return join(base, "tinkerglass", "mods");
}

export function readConfigFile(file: string): unknown {
  let text: string;
  try { text = readFileSync(file, "utf8"); } catch { throw new Error(`cannot read proxy config ${file}`); }
  try { return JSON.parse(text); } catch { throw new Error(`proxy config ${file} is not valid JSON`); }
}

export function parseConfig(value: unknown, env: Record<string, string | undefined> = {}): ProxyConfig {
  if (value === undefined) value = {};
  if (!object(value)) throw new Error("proxy config must be a JSON object");
  noUnknown(value, ["yanked", "refreshSeconds", "maxArchiveBytes", "uploadToken", "requestsPerMinute", "trustedProxies"], "config");
  const yanked: Yank[] = [];
  if (value.yanked !== undefined) {
    if (!Array.isArray(value.yanked)) throw new Error("config yanked must be an array");
    for (const entry of value.yanked) {
      if (!object(entry)) throw new Error("yanked entries must be objects");
      noUnknown(entry, ["source", "tag", "reason"], "yanked");
      if (typeof entry.source !== "string") throw new Error("yanked entry needs a source");
      if (entry.tag !== undefined && typeof entry.tag !== "string") throw new Error("yanked tag must be a string");
      if (entry.reason !== undefined && typeof entry.reason !== "string") throw new Error("yanked reason must be a string");
      yanked.push({
        source: githubModSource(entry.source).url,
        ...(entry.tag !== undefined ? { tag: entry.tag } : {}),
        ...(entry.reason !== undefined ? { reason: entry.reason || "yanked" } : {}),
      });
    }
  }
  const refreshSeconds = value.refreshSeconds ?? 3600;
  if (typeof refreshSeconds !== "number" || !Number.isSafeInteger(refreshSeconds) || refreshSeconds < 0 || refreshSeconds > 2147483)
    throw new Error("config refreshSeconds must be an integer from 0 to 2147483");
  const maxArchiveBytes = value.maxArchiveBytes ?? device.limits.ram_bytes;
  if (typeof maxArchiveBytes !== "number" || !Number.isSafeInteger(maxArchiveBytes) || maxArchiveBytes <= 0 ||
      maxArchiveBytes > device.limits.ram_bytes)
    throw new Error(`config maxArchiveBytes must be 1..${device.limits.ram_bytes}`);
  const uploadToken = value.uploadToken ?? env.TG_PROXY_UPLOAD_TOKEN;
  if (uploadToken !== undefined && (typeof uploadToken !== "string")) throw new Error("config uploadToken must be a string");
  const requestsPerMinute = value.requestsPerMinute === undefined ? 5 : value.requestsPerMinute;
  if (typeof requestsPerMinute !== "number" || !Number.isSafeInteger(requestsPerMinute) || requestsPerMinute < 1)
    throw new Error("config requestsPerMinute must be a positive integer");
  const proxies = value.trustedProxies === undefined ? [] : value.trustedProxies;
  if (!Array.isArray(proxies)) throw new Error("config trustedProxies must be an array of IP addresses");
  const trustedProxies = proxies.map((address: unknown) => {
    const ip = typeof address === "string" ? canonicalIp(address) : undefined;
    if (!ip) throw new Error("config trustedProxies must contain only IP addresses");
    return ip;
  });
  return { yanked, refreshSeconds, maxArchiveBytes, requestsPerMinute, trustedProxies, ...(uploadToken ? { uploadToken } : {}) };
}
