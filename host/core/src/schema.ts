import { validateMod, validateRelease } from "./gen/validators.js";
import type { Manifest } from "./mod/manifest.ts";
import type { ModReleaseMeta } from "./mod/release.ts";

type Validator = typeof validateMod;

function validate(validator: Validator, value: unknown, where: string): void {
  if (validator(value)) return;
  const details = validator.errors
    ?.filter((error) => error.keyword !== "if")
    .map(
      (error) =>
        `${error.instancePath || "/"} ${error.keyword === "false schema" ? "is not allowed" : (error.message ?? error.keyword)}`,
    )
    .join("; ");
  throw new Error(`${where}: ${details || "invalid JSON"}`);
}

/** Validate manifest structure; validateManifest also checks semantic relationships. */
export function validateModSchema(value: unknown, where = "mod.json"): asserts value is Manifest {
  validate(validateMod, value, where);
}

/** Validate release metadata structure; readModRelease also checks semantics and archive contents. */
export function validateReleaseSchema(value: unknown, where = "release.json"): asserts value is ModReleaseMeta {
  validate(validateRelease, value, where);
}
