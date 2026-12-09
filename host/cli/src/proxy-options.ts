import { resolve } from "node:path";
import type { Args } from "./registry.ts";

export function proxyOptions(a: Args, defaultPort = 8787) {
  const flag = (k: string) => (typeof a.flags.get(k) === "string" ? String(a.flags.get(k)) : undefined);
  for (const key of ["proxy-port", "proxy-dir", "proxy-config"]) {
    const value = a.flags.get(key);
    if (value === true || value === "") throw new Error(`--${key} needs a value`);
  }
  const port = Number(flag("proxy-port") ?? defaultPort);
  if (!Number.isInteger(port) || port < 0 || port > 65535) throw new Error("invalid --proxy-port");
  const config = flag("proxy-config");
  return {
    port, ...(flag("proxy-dir") ? { dir: resolve(flag("proxy-dir")!) } : {}),
    ...(config ? { configFile: resolve(config) } : {}),
  };
}
