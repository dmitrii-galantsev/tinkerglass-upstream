// stands in for the site's virtual:tg-facts module (vite.config.ts) in the catalog browser test: no build facts
import type { Facts } from "../../facts.ts";

const facts: Facts = { version: null, sdk: null, git: null, built: null, bundleSize: null, mods: [], commits: [], head: null, repo: null };
export default facts;
