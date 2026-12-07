import { createHash } from "node:crypto";
import contract from "../../../contract/mod-proxy.json" with { type: "json" };

export const MAX_BUNDLES = contract.limits.attestation_bundles;
export const MAX_BUNDLE_BYTES = contract.limits.attestation_bundle_bytes;

const object = (value: unknown): value is Record<string, unknown> =>
  !!value && typeof value === "object" && !Array.isArray(value);

export function canonicalJson(value: unknown): string {
  if (Array.isArray(value)) return `[${value.map(canonicalJson).join(",")}]`;
  if (object(value))
    return `{${Object.keys(value).sort().filter((k) => value[k] !== undefined)
      .map((k) => `${JSON.stringify(k)}:${canonicalJson(value[k])}`).join(",")}}`;
  return JSON.stringify(value);
}

export const bundleId = (bundle: unknown) => createHash("sha256").update(canonicalJson(bundle)).digest("hex");
