#!/usr/bin/env node
// Deletes the named files and folders, but only inside the temporary folders of the Studio.
import { spawnSync } from "node:child_process";
import { existsSync, lstatSync, readdirSync, realpathSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { basename, dirname, isAbsolute, join, relative, resolve, sep } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

import { DRAFT_DIRS, EDITABLE_SOURCE, draftRoots } from "./clean_drafts.mjs";
import { defaultWorkspaceBase } from "./feature_workspaces.mjs";

const SCRATCHPAD = /^[^/]+\/scratchpad\/./;

function git(root, args) {
  const result = spawnSync("git", args, { cwd: root, encoding: "utf8", windowsHide: true });
  if (result.error || result.status !== 0) throw new Error(`git ${args[0]} failed in ${root}: ${result.error?.message || result.stderr}`);
  return result.stdout.trim();
}

// A workspace runs its own copy of this file, while the registry stands beside the main checkout.
function mainStudioRoot() {
  const here = fileURLToPath(new URL("../..", import.meta.url));
  return dirname(git(here, ["rev-parse", "--path-format=absolute", "--git-common-dir"]));
}

function exists(path) {
  return Boolean(lstatSync(path, { throwIfNoEntry: false }));
}

function inside(folder, path) {
  const way = relative(folder, path);
  return way && way !== ".." && !way.startsWith(`..${sep}`) && !isAbsolute(way) ? way.split(sep).join("/") : "";
}

function inspect(path) {
  const pending = [path];
  let size = 0;
  while (pending.length) {
    const current = pending.pop();
    const stat = lstatSync(current);
    const name = basename(current);
    if (stat.isSymbolicLink()) return { reason: `holds a link: ${current}` };
    if (name === ".git") return { reason: `holds a Git repository: ${dirname(current)}` };
    if (name === ".keep") return { reason: `marked to be kept: ${current}` };
    if (stat.isDirectory()) for (const child of readdirSync(current)) pending.push(join(current, child));
    else if (EDITABLE_SOURCE.test(name)) return { reason: `holds an editable source: ${current}` };
    else size += stat.size;
  }
  return { size };
}

function check(path, { roots, scratchBase }) {
  // Links in the way are followed, so the decision is about the place that would really lose its files.
  const target = join(realpathSync.native(dirname(path)), basename(path));
  if (existsSync(scratchBase) && SCRATCHPAD.test(inside(realpathSync.native(scratchBase), target))) return { target, ...inspect(target) };
  for (const root of roots) {
    if (!DRAFT_DIRS.some((name) => inside(join(root, name), target))) continue;
    for (let parent = dirname(target); inside(root, parent); parent = dirname(parent)) {
      if (exists(join(parent, ".keep"))) return { reason: `marked to be kept: ${join(parent, ".keep")}` };
    }
    if (git(root, ["--literal-pathspecs", "ls-files", "--", inside(root, target)])) return { reason: "tracked by Git" };
    return { target, ...inspect(target) };
  }
  return { reason: `outside the temporary folders (leads to ${target})` };
}

export function removeTemp(paths, { studioRoot, base = defaultWorkspaceBase(studioRoot), scratchBase = join(tmpdir(), "claude", "s") }) {
  const roots = [studioRoot, ...draftRoots(studioRoot, base).map((root) => root.path)].map((path) => realpathSync.native(path));
  return paths.map((path) => {
    const full = resolve(path);
    if (!exists(full)) return { path, missing: true };
    try {
      const { target, reason, size } = check(full, { roots, scratchBase });
      if (reason) return { path, reason };
      rmSync(target, { recursive: true, force: true, maxRetries: 3, retryDelay: 200 });
      return { path, size };
    } catch (error) {
      return { path, reason: error.message };
    }
  });
}

function main(argv) {
  if (!argv.length || argv.some((arg) => !arg || arg.startsWith("-"))) {
    throw new Error("usage: remove_temp.mjs <file or folder inside tmp/, build/ or the scratchpad>...");
  }
  const results = removeTemp(argv, { studioRoot: mainStudioRoot() });
  for (const { path, missing, reason, size } of results) {
    console.log(missing ? `nothing at ${path}` : reason ? `NOT removed ${path}: ${reason}` : `removed ${path} (${(size / 1e6).toFixed(1)} MB)`);
  }
  return results.some((result) => result.reason) ? 1 : 0;
}

if (process.argv[1] && import.meta.url === pathToFileURL(resolve(process.argv[1])).href) {
  try {
    process.exitCode = main(process.argv.slice(2));
  } catch (error) {
    console.error(error.message);
    process.exitCode = 1;
  }
}
