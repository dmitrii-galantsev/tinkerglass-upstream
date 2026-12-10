import { parseArgs } from "node:util";
import { serveProxy } from "./server.ts";

const { values } = parseArgs({
  options: {
    port: { type: "string", default: "8787" }, host: { type: "string", default: "127.0.0.1" },
    dir: { type: "string" }, config: { type: "string" }, prefix: { type: "string" },
  },
  strict: true,
});
if (values.config === "") throw new Error("--config must not be empty");
const port = Number(values.port);
if (!Number.isInteger(port) || port < 0 || port > 65535) throw new Error("invalid --port");
const running = await serveProxy({
  port, host: values.host, ...(values.dir ? { dir: values.dir } : {}),
  ...(values.config ? { configFile: values.config } : {}), ...(values.prefix ? { prefix: values.prefix } : {}),
});
process.stdout.write(`mod proxy at ${running.url}/repos\n`);
await new Promise<void>((resolve) => { process.once("SIGINT", resolve); process.once("SIGTERM", resolve); });
await running.close();
