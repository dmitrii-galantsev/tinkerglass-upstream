import { sha256Hex, type Bundle, type FileEntry } from "../bundle.ts";
import { device } from "../contract.ts";
import { githubModSource } from "./source.ts";

export interface Origin {
  kind: "site" | "build" | "local";
  repository?: string;
  commit?: string;
  pull?: number;
  title?: string;
  ref?: string;
  run?: number;
}
export interface Origins { platform: Origin; mods: Record<string, Origin> }

function parseOrigin(input: unknown): Origin {
  if (!input || typeof input !== "object") throw new Error("invalid source record");
  const o = input as Origin;
  if (o.kind !== "site" && o.kind !== "build" && o.kind !== "local" ||
      o.repository !== undefined && (typeof o.repository !== "string" || githubModSource(o.repository).url !== o.repository) ||
      o.commit !== undefined && (typeof o.commit !== "string" || !/^[a-f0-9]{7,40}$/.test(o.commit)) ||
      [o.pull, o.run].some(n => n !== undefined && (!Number.isSafeInteger(n) || n < 1)) ||
      o.title !== undefined && (typeof o.title !== "string" || o.title.length > 300) ||
      o.ref !== undefined && (typeof o.ref !== "string" || !/^[A-Za-z0-9._/-]{1,200}$/.test(o.ref)))
    throw new Error("invalid source record");
  return { kind: o.kind, repository: o.repository, commit: o.commit, pull: o.pull, title: o.title, ref: o.ref, run: o.run };
}

export function parseOrigins(text: string): Origins {
  const value = JSON.parse(text);
  if (value?.schema !== 1 || !value.mods || typeof value.mods !== "object" || Array.isArray(value.mods))
    throw new Error("invalid install sources");
  const mods = Object.entries(value.mods).map(([id, o]) => {
    if (!/^[a-z][a-z0-9_]{1,31}$/.test(id)) throw new Error("invalid source mod");
    return [id, parseOrigin(o)] as const;
  });
  return { platform: parseOrigin(value.platform), mods: Object.fromEntries(mods) };
}

export async function withOrigins(bundle: Bundle, origins: Origins): Promise<Bundle> {
  const path = device.files.mod_release;
  if (bundle.files.has(path)) throw new Error("platform source record already present");
  const text = JSON.stringify({ schema: 1, ...origins });
  parseOrigins(text);
  const data = new TextEncoder().encode(text);
  const entry: FileEntry = { path, size: data.length, sha256: await sha256Hex(data), mode: "0644", label: "file" };
  const runtime = { files: [...bundle.meta.runtime.files, entry] };
  return { ...bundle, files: new Map(bundle.files).set(path, data), meta: { ...bundle.meta, runtime } };
}
