declare global {
  interface ImportMetaEnv {
    readonly VITE_TG_SOURCE?: string;
    readonly VITE_TG_DEV?: string;
    readonly VITE_TG_PR?: string;
    readonly VITE_TG_PR_TITLE?: string;
    readonly VITE_TG_REPO?: string;
    readonly VITE_TG_BUNDLE_SHA256?: string;
  }
}

export {};
