import tseslint from "typescript-eslint";
import svelte from "eslint-plugin-svelte";

const typed = {
  project: ["./tsconfig.json", "./host/web/tsconfig.json", "./host/web/src/service-worker/tsconfig.json"],
  extraFileExtensions: [".svelte"],
  tsconfigRootDir: import.meta.dirname,
};

export default tseslint.config(
  {
    ignores: [
      "**/node_modules/**",
      "**/gen/**",
      "**/build/**",
      "**/.svelte-kit/**",
      "**/validators.*",
      "device/lib/nanopb/**",
      "out/**",
    ],
  },
  {
    files: ["**/*.ts", "**/*.svelte", "**/*.svelte.ts"],
    extends: [tseslint.configs.recommendedTypeChecked],
    languageOptions: { parserOptions: typed },
    rules: {
      "@typescript-eslint/await-thenable": "error",
      "@typescript-eslint/no-floating-promises": "error",
      "@typescript-eslint/no-misused-promises": "error",
      "@typescript-eslint/require-await": "off",
      "@typescript-eslint/switch-exhaustiveness-check": "error",
      "no-restricted-imports": [
        "error",
        {
          patterns: [{ group: ["$lib", "$lib/*"], message: "Use the #web, #core or #mods subpath imports." }],
        },
      ],
    },
  },
  {
    files: ["**/test/**/*.ts", "**/*.test.ts"],
    rules: {
      "@typescript-eslint/no-floating-promises": [
        "error",
        {
          allowForKnownSafeCalls: [{ from: "package", package: "node:test", name: ["test", "describe", "it"] }],
        },
      ],
    },
  },
  ...svelte.configs["flat/recommended"],
  {
    files: ["**/*.svelte", "**/*.svelte.ts"],
    languageOptions: { parserOptions: { parser: tseslint.parser } },
    rules: {
      "prefer-const": "off",
      "svelte/no-navigation-without-resolve": ["error", { ignoreLinks: true }],
    },
  },
  {
    files: ["host/web/src/**/*.{ts,svelte}"],
    rules: {
      "no-restricted-syntax": [
        "error",
        {
          selector: "CallExpression[callee.name='resolve'] > Literal:first-child[value=/^\\/.+\\/$/]",
          message: 'resolve() takes the route without a trailing slash ("/app", not "/app/").',
        },
      ],
    },
  },
);
