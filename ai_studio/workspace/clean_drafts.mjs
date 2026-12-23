#!/usr/bin/env node
// Lists old drafts and builds of the Studio, every game and feature workspace; deletes them with --apply.
import { spawnSync } from "node:child_process";
import { existsSync, lstatSync, readFileSync, readdirSync, rmSync } from "node:fs";
import { basename, join, resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

import { defaultWorkspaceBase } from "./feature_workspaces.mjs";

const STUDIO_ROOT = resolve(fileURLToPath(new URL("../..", import.meta.url)));
export const DRAFT_DIRS = ["tmp", "build"];
export const EDITABLE_SOURCE = /[.](blend|psd|psb|kra|xcf|ase|aseprite|afphoto|afdesign|spp|aep|prproj|drp|rpp)$/i;
const DAY_MS = 24 * 60 * 60 * 1000;
export const DEFAULT_DAYS = Object.freeze({ workspace: 3, game: 14 });

function git(root, args) {
  const result = spawnSync("git", args, { cwd: root, encoding: "utf8", windowsHide: true, maxBuffer: 64 * 1024 * 1024 });
  // `git grep` exits 1 when nothing matches.
  if (result.error || result.status > 1) throw new Error(`git ${args[0]} failed in ${root}: ${result.error?.message || result.stderr}`);
  return result.stdout;
}

function subdirectories(path) {
  if (!existsSync(path)) return [];
  return readdirSync(path, { withFileTypes: true }).filter((entry) => entry.isDirectory()).map((entry) => join(path, entry.name));
}

export function draftRoots(studioRoot, base = defaultWorkspaceBase(studioRoot)) {
  const games = [...subdirectories(join(studioRoot, "games")), ...subdirectories(join(studioRoot, "games", "private"))]
    .filter((path) => existsSync(join(path, "game.json")))
    .map((path) => ({ path, label: basename(path), type: "game" }));
  const roots = [{ path: studioRoot, label: "studio", type: "game" }, ...games];
  const active = join(base, ".feature-workspaces", "active");
  for (const name of existsSync(active) ? readdirSync(active).filter((file) => file.endsWith(".json")) : []) {
    const record = JSON.parse(readFileSync(join(active, name), "utf8"));
    for (const [path, part] of [[record.gameWorktree, record.gameId], [record.studioWorktree, "studio"]]) {
      if (path && existsSync(path)) roots.push({ path, label: `${record.name}/${part}`, type: "workspace" });
    }
  }
  return roots;
}

// A link may lead to shared files outside the tree, so an entry that holds one is never deleted.
function measure(path) {
  const total = { bytes: 0, newest: 0, link: false, source: false };
  const pending = [path];
  while (pending.length) {
    const current = pending.pop();
    const stat = lstatSync(current);
    if (stat.isSymbolicLink()) {
      total.link = true;
    } else if (stat.isDirectory()) {
      for (const name of readdirSync(current)) pending.push(join(current, name));
    } else {
      total.bytes += stat.size;
      total.source ||= EDITABLE_SOURCE.test(current);
      total.newest = Math.max(total.newest, stat.mtimeMs, stat.birthtimeMs);
    }
  }
  if (!total.newest) total.newest = lstatSync(path).mtimeMs;
  return total;
}

function namedDrafts(root) {
  const named = new Set();
  for (const line of git(root, ["grep", "-I", "-o", "-h", "-E", String.raw`tmp[/\\]+[A-Za-z0-9_.-]+`]).split(/\r?\n/)) {
    const id = line.replace(/[/\\]+/g, "/");
    // A sentence may end right after the name.
    named.add(id).add(id.replace(/\.+$/, ""));
  }
  return named;
}

export function planDrafts(root, { days, now = Date.now() }) {
  const present = DRAFT_DIRS.filter((directory) => existsSync(join(root.path, directory)) && !lstatSync(join(root.path, directory)).isSymbolicLink());
  if (!present.length) return { ...root, days, entries: [] };
  const named = namedDrafts(root.path);
  const tracked = new Set(git(root.path, ["ls-files", "-z", "--", ...present]).split("\0").filter(Boolean)
    .map((path) => path.split("/").slice(0, 2).join("/")));
  const entries = present.flatMap((directory) => readdirSync(join(root.path, directory)).map((name) => {
    const id = `${directory}/${name}`;
    const path = join(root.path, directory, name);
    const { bytes, newest, link, source } = measure(path);
    const ageDays = Math.max(0, (now - newest) / DAY_MS);
    const kept = ageDays < days ? "recent"
      : tracked.has(id) ? "tracked by Git"
        : link ? "holds a link"
          : source ? "holds editable sources"
          : named.has(id) ? "named in the repository"
            : existsSync(join(path, ".keep")) ? "holds .keep" : null;
    return { id, path, bytes, ageDays, kept };
  }));
  return { ...root, days, entries };
}

export function removeDrafts(plan, { now = Date.now() } = {}) {
  const failed = [];
  let bytes = 0;
  for (const entry of plan.entries.filter((item) => !item.kept)) {
    try {
      const current = measure(entry.path);
      if (current.link || (now - current.newest) / DAY_MS < plan.days) continue;
      rmSync(entry.path, { recursive: true, force: true });
      bytes += entry.bytes;
    } catch (error) {
      failed.push({ id: entry.id, error: error.message });
    }
  }
  return { bytes, failed };
}

function parseArgs(argv) {
  const options = { apply: false, json: false, days: { ...DEFAULT_DAYS }, only: "", root: STUDIO_ROOT, base: undefined };
  const args = [...argv];
  while (args.length) {
    const arg = args.shift();
    if (arg === "--apply") options.apply = true;
    else if (arg === "--json") options.json = true;
    else if (["--workspace-days", "--game-days"].includes(arg)) {
      const value = Number(args.shift());
      if (!Number.isFinite(value) || value < 1) throw new Error(`${arg} takes a number of days, at least 1`);
      options.days[arg.slice(2, -5)] = value;
    } else if (["--only", "--base", "--root"].includes(arg) && args.length) options[arg.slice(2)] = args.shift();
    else throw new Error("usage: clean_drafts.mjs [--only <studio, game or workspace>] [--workspace-days 3] [--game-days 14] [--apply] [--json]");
  }
  return options;
}

const size = (bytes) => bytes >= 1e9 ? `${(bytes / 1e9).toFixed(1)} GB` : `${Math.round(bytes / 1e6)} MB`;
const sum = (entries) => entries.reduce((total, entry) => total + entry.bytes, 0);

function printPlan(plan, removed) {
  const old = plan.entries.filter((entry) => !entry.kept);
  const protectedOld = plan.entries.filter((entry) => entry.kept && entry.kept !== "recent");
  console.log(`${plan.label}: ${size(sum(plan.entries))}; untouched for ${plan.days} days: ${size(sum(old))}`);
  for (const entry of [...old].sort((a, b) => b.bytes - a.bytes).slice(0, 12)) console.log(`  ${size(entry.bytes).padStart(8)}  ${Math.floor(entry.ageDays)} d  ${entry.id}`);
  if (old.length > 12) console.log(`  and ${old.length - 12} smaller`);
  if (protectedOld.length) {
    const reasons = Map.groupBy(protectedOld, (entry) => entry.kept);
    console.log(`  kept although old: ${[...reasons].map(([reason, entries]) => `${entries.length} ${reason} (${size(sum(entries))})`).join(", ")}`);
  }
  for (const failure of removed?.failed || []) console.log(`  not deleted: ${failure.id}: ${failure.error}`);
}

export function main(argv = process.argv.slice(2)) {
  const options = parseArgs(argv);
  const roots = draftRoots(resolve(options.root), options.base && resolve(options.base))
    .filter((root) => !options.only || root.label === options.only || root.label.split("/")[0] === options.only);
  if (options.only && !roots.length) throw new Error(`no game or workspace is called '${options.only}'`);
  const plans = roots.map((root) => planDrafts(root, { days: options.days[root.type] })).filter((plan) => plan.entries.length);
  const results = plans.map((plan) => ({ plan, removed: options.apply ? removeDrafts(plan) : null }));
  const old = sum(plans.flatMap((plan) => plan.entries.filter((entry) => !entry.kept)));
  const freed = results.reduce((total, { removed }) => total + (removed?.bytes || 0), 0);
  if (options.json) console.log(JSON.stringify({ applied: options.apply, oldBytes: old, freedBytes: freed, plans }, null, 2));
  else {
    for (const { plan, removed } of results.sort((a, b) => sum(b.plan.entries) - sum(a.plan.entries))) printPlan(plan, removed);
    console.log(options.apply ? `Deleted ${size(freed)}.` : `Dry run: ${size(old)} would go; pass --apply to delete.`);
  }
  return results.some(({ removed }) => removed?.failed.length) ? 1 : 0;
}

if (process.argv[1] && import.meta.url === pathToFileURL(resolve(process.argv[1])).href) {
  try {
    process.exitCode = main();
  } catch (error) {
    console.error(`error: ${error.message}`);
    process.exitCode = 2;
  }
}
