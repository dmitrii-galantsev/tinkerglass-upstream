import type { ErrorObject } from "ajv";

interface Validator {
  (value: unknown): boolean;
  errors?: ErrorObject[] | null;
}

export const validateMod: Validator;
export const validateRelease: Validator;
export const validateModContract: Validator;
