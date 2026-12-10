import { readFileSync } from "node:fs";
import {
  createAdminToken, ATTESTATIONS_WRITE_SCOPE, ADMIN_TOKEN_SCOPES, ADMIN_TOKEN_TTL_SECONDS, type AdminTokenScope,
} from "../../proxy/src/admin-auth.ts";
import { serveProxy } from "../../proxy/src/server.ts";
import { proxyOptions } from "./proxy-options.ts";
import { MOD, register } from "./registry.ts";

register(`${MOD}proxy token`, {
  summary: "create an Ed25519 JWT for mod proxy admin operations (maximum lifetime 1 hour)",
  usage: "tg mod proxy token --key=<private-key.pem> [--expires-in=<seconds>] [--scope=<scope[,scope...]>]",
  run: (a, out) => {
    if (a.pos.length) throw new Error("tg mod proxy token takes no arguments");
    for (const [key, value] of a.flags) {
      if (!["key", "expires-in", "scope", "json"].includes(key))
        throw new Error(`unknown mod proxy token option --${key}`);
      if (key !== "json" && (value === true || value === ""))
        throw new Error(`--${key} needs a value`);
    }
    const keyPath = a.flags.get("key");
    if (typeof keyPath !== "string") throw new Error("--key needs a private key PEM file");
    const expiresIn = a.flags.get("expires-in");
    let lifetime = ADMIN_TOKEN_TTL_SECONDS;
    if (expiresIn !== undefined) {
      if (typeof expiresIn !== "string" || !/^\d+$/.test(expiresIn))
        throw new Error("--expires-in must be a positive number of seconds");
      lifetime = Number(expiresIn);
    }
    const scopeValue = a.flags.get("scope");
    const scopes: AdminTokenScope[] = [];
    if (scopeValue === undefined) scopes.push(ATTESTATIONS_WRITE_SCOPE);
    else {
      if (typeof scopeValue !== "string") throw new Error("--scope needs a comma-separated scope list");
      for (const scope of scopeValue.split(",")) {
        const supported = ADMIN_TOKEN_SCOPES.find((candidate) => candidate === scope);
        if (!supported) throw new Error(`unsupported admin scope ${scope}`);
        scopes.push(supported);
      }
    }
    let privateKey: string;
    try { privateKey = readFileSync(keyPath, "utf8"); }
    catch (error) { throw new Error(`cannot read admin private key ${keyPath}`, { cause: error }); }
    const token = createAdminToken(privateKey, Date.now(), lifetime, scopes);
    out(token, { ok: true, token, expiresIn: lifetime, scope: scopes.join(" ") });
    return 0;
  },
});

register(`${MOD}proxy`, {
  summary: "run the mod marketplace proxy; cache announced GitHub mods and refresh stars periodically",
  usage: "tg mod proxy [--proxy-port=8787] [--host=127.0.0.1] [--proxy-dir=<dir>] [--proxy-config=proxy.json] (default dir: $XDG_CACHE_HOME/tinkerglass/mods if absolute, otherwise ~/.cache/tinkerglass/mods)",
  run: async (a, out) => {
    if (a.pos.length) throw new Error("tg mod proxy takes no arguments");
    for (const [key, value] of a.flags) {
      if (!["proxy-port", "host", "proxy-dir", "proxy-config", "json"].includes(key))
        throw new Error(`unknown mod proxy option --${key}`);
      if (key !== "json" && (value === true || value === "")) throw new Error(`--${key} needs a value`);
    }
    const host = a.flags.get("host");
    const running = await serveProxy({ ...proxyOptions(a), host: typeof host === "string" ? host : "127.0.0.1" });
    out(`mod proxy at ${running.url}/repos; Ctrl-C to stop`, { ok: true, url: running.url });
    await new Promise<void>((resolve) => {
      const stop = () => {
        process.off("SIGINT", stop);
        process.off("SIGTERM", stop);
        resolve();
      };
      process.once("SIGINT", stop);
      process.once("SIGTERM", stop);
    });
    await running.close();
    return 0;
  },
});
