import { serveProxy } from "../../proxy/src/server.ts";
import { proxyOptions } from "./proxy-options.ts";
import { MOD, register } from "./registry.ts";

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
    out(`mod proxy at ${running.url}/mods; Ctrl-C to stop`, { ok: true, url: running.url });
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
