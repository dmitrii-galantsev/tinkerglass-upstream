import { device } from "#core/contract.ts";
import { buildLabel, parseGitHubTarget, type BuildDescriptor, type PullInfo } from "#core/mod/builds.ts";
import { sdkCompatible } from "#core/mod/release.ts";
import type { KnownMod } from "#core/mod/proxy.ts";
import { addBrowserRepository } from "./mod-proxy.ts";
import { buildSelectionKey, compatibleManifest, type SelectedBuild } from "./mod-catalog.ts";
import { discover, features, resolveBrowserBuild } from "./mod-builds.ts";
import { feedItems, matchesFeed, repoActivity, runCommit, sourceFromInput, type FeedItem } from "./github-feed.ts";
import type { ExtraSource } from "./extra-sources.ts";

export const channels = ["All", "This site", "Releases", "Pull requests", "Builds", "Repositories"] as const;
export type Channel = typeof channels[number];
export function filterFeed(items: FeedItem[], query: string, channel: Channel) {
  const groups = { pull: "Pull requests", repo: "Repositories", run: "Builds", release: "Releases" };
  return items.filter(item => (channel === "All" || channel === groups[item.type]) && matchesFeed(item, query));
}

export async function loadFeed(sources: ExtraSource[], show: (items: FeedItem[], notice: string) => void) {
  const notes = new Set<string>();
  let items: FeedItem[] = [];
  try {
    const data = await discover(sources);
    if (data.stale) notes.add(`Last GitHub refresh: ${data.generatedAt}.`);
    if (data.notice) notes.add(data.notice);
    items = feedItems(data);
  } catch (error) { notes.add(String(error)); }
  const publish = () => show([...items].sort((a, b) => b.updated.localeCompare(a.updated)), [...notes].join(" "));
  publish();
  const repositories = new Map(sources.map(s => [s.repository, s]));
  for (const item of items) if (item.type === "pull" && !repositories.has(item.repository))
    repositories.set(item.repository, sourceFromInput(item.repository, item.kind));
  for (const source of repositories.values()) {
    if ([...notes].some(note => /rate limit/i.test(note))) break;
    const result = await repoActivity(source, sources.includes(source));
    for (const error of result.errors) notes.add(error);
    items = items.map(item => {
      if (item.repository !== source.repository || !item.number) return item;
      const run = item.commit ? result.byCommit.get(item.commit) : result.pulls.get(item.number);
      return run ? { ...item, ...run } : item;
    });
    items.push(...result.items);
    publish();
  }
}

export function selectBuild(build: BuildDescriptor, pull: PullInfo | undefined, installed: string[], firmware: string,
  sdk: string, ref?: string, run?: number, platform = device.platform): SelectedBuild {
  if (run && build.run.id !== run) throw new Error(`The marketplace returned run #${build.run.id}, not #${run}. Nothing selected.`);
  if (build.platform && build.platform.sdk !== device.sdk)
    throw new Error(`This platform needs SDK ${build.platform.sdk}. The app uses ${device.sdk}.`);
  if (build.mod && (!sdkCompatible(build.mod.sdk) || !compatibleManifest(build.mod.manifest, platform, firmware, false, sdk)))
    throw new Error(`This mod is incompatible with firmware ${firmware || "unknown"} or SDK ${sdk}.`);
  const mods = (build.platform?.mods ?? []).map(m => m.id).filter(id => installed.includes(id));
  return { key: buildSelectionKey(build), build, mods, label: buildLabel(build, pull, ref),
    ...(pull ? { pull } : {}), ...(ref ? { ref } : {}) };
}

export type TryContext = {
  platform?: string;
  sources: string[]; builds: SelectedBuild[]; installedIds: string[]; firmware: string; sdk: string; allowUntrusted: boolean;
  addMods: (mods: KnownMod[]) => void; addBuild: (selection: SelectedBuild) => void; busy: (busy: boolean) => void;
};

export async function tryGitHub(raw: string, ctx: TryContext) {
  const target = parseGitHubTarget(raw);
  if (target.kind === "repo" || target.kind === "release") {
    ctx.addMods(await addBrowserRepository(target.source.url, ctx.sources, ctx.firmware, ctx.sdk,
      ctx.allowUntrusted, target.kind === "release" ? target.tag : undefined, ctx.platform));
    return;
  }
  if (!ctx.allowUntrusted) throw new Error('Enable "Show and install untrusted mods" in Developer settings to install builds.');
  if (!(await features()).builds) throw new Error("This marketplace does not offer PR builds.");
  const request = target.kind === "pull" ? { pull: target.number } : { ref: target.kind === "run" ? await runCommit(target) : target.ref };
  const { build, pull } = await resolveBrowserBuild(target.source, request);
  const selection = selectBuild(build, pull, ctx.installedIds, ctx.firmware, ctx.sdk,
    target.kind === "ref" ? target.ref : undefined, target.kind === "run" ? target.run : undefined, ctx.platform);
  if (ctx.builds.some(item => item.key === selection.key)) throw new Error("This build is already selected.");
  ctx.addBuild(selection);
}
