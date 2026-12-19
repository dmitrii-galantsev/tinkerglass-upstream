// `tg config`: the settings of a mod as the goggles hold them. The schema (types, live marks, secrets)
// comes from the installed version's settings file, so a checkout without that mod's mod.json still
// shows what is secret and what applies live; unsetting a key edits the mod's line-based conf file.
import { device, devPath } from "../../core/src/contract.ts";
import { shOk, shq, type Device } from "../../core/src/device.ts";
import { getConfig, reloadSession, setConfig } from "../../core/src/install.ts";

export interface SchemaField { type: string; live: boolean; secret: boolean }

/** The fields of `mod` in the installed settings file (host/core plan.ts settingsText writes it). */
export function parseSettingsSchema(text: string, mod: string): Record<string, SchemaField> {
  const fields: Record<string, SchemaField> = {};
  for (const line of text.split("\n")) {
    const f = line.split("\t");
    if (f[1] !== mod || !f[2]) continue;
    if (["bool", "int", "enum", "string", "pin"].includes(f[0])) fields[f[2]] ??= { type: f[0], live: false, secret: false };
    else if ((f[0] === "live" || f[0] === "secret") && fields[f[2]]) fields[f[2]][f[0]] = true;
  }
  return fields;
}

/** The installed version's schema of a mod; null when the goggles' settings file cannot be read. */
export async function installedSchema(dev: Device, mod: string): Promise<Record<string, SchemaField> | null> {
  const r = await dev.sh(`cat ${shq(devPath("current", device.files.settings))}`);
  return r.code === 0 ? parseSettingsSchema(r.out, mod) : null;
}

/** A conf file's text without the lines of `keys`; `removed` says which of them it held. */
export function removeKeys(text: string, keys: string[]): { text: string; removed: string[] } {
  const removed = new Set<string>();
  const kept = text.split("\n").filter((line) => {
    const key = keys.find((k) => line.startsWith(`${k}=`));
    if (key) removed.add(key);
    return !key;
  });
  const out = kept.join("\n");
  return { text: out === "" || out.endsWith("\n") ? out : `${out}\n`, removed: keys.filter((k) => removed.has(k)) };
}

/** Delete keys from `<mod>.conf` (a key absent from the file is not an error). Written next to the file and
 *  renamed, like tgd's own writer, so a mod that polls it never reads half a file. */
export async function unsetKeys(dev: Device, mod: string, keys: string[]): Promise<string[]> {
  if (!/^[a-z][a-z0-9_]{0,62}$/.test(mod)) throw new Error(`${mod} is not a mod id`);
  for (const k of keys) if (!/^[A-Za-z0-9_]{1,63}$/.test(k)) throw new Error(`${k} is not a setting name`);
  const path = devPath("config", `${mod}.conf`);
  const r = await dev.sh(`cat ${shq(path)}`);
  if (r.code !== 0) return [];
  const { text, removed } = removeKeys(r.out, keys);
  if (!removed.length) return [];
  const tmp = `${path}.unset`;
  await shOk(dev, `printf %s ${shq(text)} > ${shq(tmp)} && chmod 644 ${shq(tmp)} && mv -f ${shq(tmp)} ${shq(path)}`);
  return removed;
}

export interface ConfigOutcome {
  config: Record<string, string>;
  reload: boolean;
  removed: string[];
  /** keys of this change that are not live (the change restarts the mods) */
  notLive: string[];
  schema: Record<string, SchemaField> | null;
}

/** Show, change and/or unset settings; a change the mod does not pick up by itself reloads the mods. */
export async function changeConfig(
  dev: Device, mod: string, values: Record<string, string>, unset: string[], log: (s: string) => void,
): Promise<ConfigOutcome> {
  const schema = await installedSchema(dev, mod).catch(() => null);
  const touched = [...Object.keys(values), ...unset];
  if (!touched.length) return { config: await getConfig(dev, mod), reload: false, removed: [], notLive: [], schema };
  let config: Record<string, string> | undefined;
  let reload = false;
  if (Object.keys(values).length) ({ config, reload } = await setConfig(dev, mod, values));
  const removed = unset.length ? await unsetKeys(dev, mod, unset) : [];
  if (removed.length) {
    config = await getConfig(dev, mod);
    reload ||= removed.some((k) => !schema?.[k]?.live);
  }
  const notLive = touched.filter((k) => !schema?.[k]?.live);
  if (reload) {
    log(`${notLive.join(", ")} ${notLive.length === 1 ? "is" : "are"} not live: restarting ${mod} (the mods reload)`);
    const s = await reloadSession(dev, { log });
    if (!s.ok) throw new Error("the mods did not come back after the reload (./tg logs)");
  }
  return { config: config ?? (await getConfig(dev, mod)), reload, removed, notLive: reload ? notLive : [], schema };
}
