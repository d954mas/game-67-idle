#!/usr/bin/env node
import { execFileSync } from "node:child_process";
import { randomUUID } from "node:crypto";
import {
  existsSync,
  lstatSync,
  mkdirSync,
  readFileSync,
  readdirSync,
  realpathSync,
  renameSync,
  rmSync,
  rmdirSync,
  statSync,
  writeFileSync,
} from "node:fs";
import { createServer } from "node:net";
import { hostname } from "node:os";
import { basename, dirname, join, relative, resolve, sep } from "node:path";
import { pathToFileURL } from "node:url";

import { hasCopiedGameTooling } from "../game_tools/lib/copied_tooling.mjs";
import { parseDoc } from "../taskboard/store.mjs";
import { selectTaskboardStore, validateTaskboardStoresDetailed } from "../taskboard/stores.mjs";
import { listGameMounts, runPrivateGamePreflight } from "./games.mjs";

export const FEATURE_WORKSPACE_SCHEMA = "ai_studio.feature_workspace.v1";
export const FEATURE_WORKSPACE_RECORD_SCHEMA = "ai_studio.feature_workspace_record.v1";

const TASK_ID_PATTERN = /^T\d{4,}$/;
const PROJECT_ID_PATTERN = /^P\d{3,}$/;
const EPIC_ID_PATTERN = /^E\d{3,}$/;
const GAME_ID_PATTERN = /^[a-z][a-z0-9-]*$/;
const WORKSPACE_NAME_PATTERN = /^[a-z0-9](?:[a-z0-9-]{0,46}[a-z0-9])?$/;
const ELIGIBLE_TASK_STATUSES = new Set(["backlog", "todo", "doing"]);

function git(root, args, { trim = true, ...options } = {}) {
  try {
    // Workspace paths sit deeper than their sources; without long paths Windows checkout and removal fail at MAX_PATH.
    const output = execFileSync("git", [
      "-c", `safe.directory=${String(resolve(root)).replace(/\\/g, "/")}`,
      "-c", "core.longpaths=true",
      ...args,
    ], {
      cwd: resolve(root),
      encoding: "utf8",
      maxBuffer: 64 * 1024 * 1024,
      stdio: ["ignore", "pipe", "pipe"],
      ...options,
    });
    return trim ? output.trim() : output;
  } catch (error) {
    const stderrLines = String(error?.stderr || "").trim().split(/\r?\n/).filter(Boolean);
    const stderr = stderrLines.findLast((line) => !line.startsWith("warning: unable to access")) || stderrLines.at(-1) || "";
    throw new Error(stderr || error.message || `git ${args[0]} failed`);
  }
}

function gitSucceeds(root, args) {
  try {
    git(root, args);
    return true;
  } catch {
    return false;
  }
}

function optionName(raw) {
  return raw.slice(2).replace(/-([a-z])/g, (_, letter) => letter.toUpperCase());
}

function normalizeTaskId(value) {
  const id = String(value || "").trim().toUpperCase();
  if (!TASK_ID_PATTERN.test(id)) throw new Error("task must use the T#### form with its allocator rollover digits");
  return id;
}

function normalizeGameId(value) {
  const id = String(value || "").trim();
  if (!GAME_ID_PATTERN.test(id)) throw new Error("game id must be lowercase kebab-case");
  return id;
}

function normalizePort(value, label) {
  const port = Number(value);
  if (!Number.isInteger(port) || port < 1024 || port > 65535) throw new Error(`${label} must be a port from 1024 to 65535`);
  return port;
}

export function normalizeWorkspaceName(value) {
  const name = String(value || "")
    .trim()
    .toLowerCase()
    .replace(/[ _]+/g, "-")
    .replace(/-+/g, "-");
  if (!WORKSPACE_NAME_PATTERN.test(name)) {
    throw new Error("workspace name must be 1-48 lowercase letters, digits, or internal hyphens");
  }
  return name;
}

export function defaultWorkspaceBase(studioRoot) {
  const root = resolve(studioRoot);
  return join(dirname(root), `${basename(root)}-workspaces`);
}

export function parseCommandLine(argv) {
  const args = [...argv];
  const command = args.shift();
  const commands = new Set([
    "new", "list", "check", "prepare-python", "recover", "reallocate-ports", "remove", "remove-merged", "forget-missing",
  ]);
  if (!commands.has(command)) {
    throw new Error("command must be new, list, check, prepare-python, recover, reallocate-ports, remove, remove-merged, or forget-missing");
  }
  const registryWide = new Set(["new", "list", "remove-merged", "forget-missing"]);
  const options = {};
  if (!registryWide.has(command) && args[0] && !args[0].startsWith("--")) {
    options.name = normalizeWorkspaceName(args.shift());
  }
  const booleans = new Set(["json", "noTask", "apply", "python", "withArt"]);
  const allowed = new Set(command === "new"
    ? ["game", "task", "noTask", "name", "root", "base", "branch", "devapiPort", "webPort", "python", "withArt", "json"]
    : command === "reallocate-ports"
      ? ["base", "devapiPort", "webPort", "json"]
      : command === "remove-merged" || command === "forget-missing"
        ? ["base", "json", "apply"]
        : ["base", "json"]);
  while (args.length) {
    const token = args.shift();
    if (!token.startsWith("--")) throw new Error(`unexpected argument '${token}'`);
    const key = optionName(token);
    if (!allowed.has(key)) throw new Error(`unknown option '${token}'`);
    if (booleans.has(key)) {
      options[key] = true;
      continue;
    }
    if (!args.length || args[0].startsWith("--")) throw new Error(`missing value for '${token}'`);
    options[key] = args.shift();
  }
  if (command === "new") {
    for (const key of ["game", "name"]) {
      if (!options[key]) throw new Error(`new requires --${key}`);
    }
    if (options.noTask && options.task) throw new Error("--no-task and --task are mutually exclusive");
    if (!options.noTask && !options.task) throw new Error("new requires --task, or --no-task for an exploration workspace");
    options.game = normalizeGameId(options.game);
    options.task = options.noTask ? null : normalizeTaskId(options.task);
    delete options.noTask;
    options.name = normalizeWorkspaceName(options.name);
    if (options.devapiPort !== undefined) options.devapiPort = normalizePort(options.devapiPort, "devapi port");
    if (options.webPort !== undefined) options.webPort = normalizePort(options.webPort, "web port");
  } else if (!registryWide.has(command) && !options.name) {
    throw new Error(`${command} requires a workspace name`);
  }
  if (command === "reallocate-ports") {
    if (options.devapiPort !== undefined) options.devapiPort = normalizePort(options.devapiPort, "devapi port");
    if (options.webPort !== undefined) options.webPort = normalizePort(options.webPort, "web port");
  }
  return { command, options };
}

function dirtySummary(porcelain) {
  const dirty = { staged: 0, unstaged: 0, untracked: 0, ignored: 0 };
  for (const entry of porcelain.split("\0").filter(Boolean)) {
    const x = entry[0];
    const y = entry[1];
    if (x === "?" && y === "?") {
      dirty.untracked += 1;
      continue;
    }
    if (x === "!" && y === "!") {
      dirty.ignored += 1;
      continue;
    }
    if (x && x !== " " && x !== "?") dirty.staged += 1;
    if (y && y !== " " && y !== "?") dirty.unstaged += 1;
  }
  return dirty;
}

export function inspectRepository(root, { requireAttached = false, label = "repository" } = {}) {
  // A directory whose .git link is gone resolves to the enclosing repository; that tree must not be judged in its place.
  const topLevel = git(root, ["rev-parse", "--show-toplevel"]);
  if (comparablePath(realpathSync.native(topLevel)) !== comparablePath(realpathSync.native(resolve(root)))) {
    throw new Error(`${label} is not a Git worktree root: ${resolve(root)}`);
  }
  const commit = git(root, ["rev-parse", "--verify", "HEAD"]);
  let ref = null;
  try {
    ref = git(root, ["symbolic-ref", "-q", "HEAD"]);
  } catch {
    if (requireAttached) throw new Error(`${label} must be on an attached branch`);
  }
  const porcelain = git(root, ["status", "--porcelain=v1", "-z", "--untracked-files=all", "--ignored=matching"], { trim: false });
  return { root: resolve(root), commit, ref, dirty: dirtySummary(porcelain) };
}

function committedText(root, commit, path) {
  return git(root, ["show", `${commit}:${path}`]);
}

function committedDoc(root, commit, path, expectedId, kind) {
  let text;
  try {
    text = committedText(root, commit, path);
  } catch {
    throw new Error(`committed ${kind} ${expectedId} is missing`);
  }
  const { fields } = parseDoc(text);
  if (fields.id !== expectedId) throw new Error(`committed ${kind} filename and frontmatter id do not match for ${expectedId}`);
  return fields;
}

function committedDocById(root, commit, directory, expectedId, kind) {
  const filenamePattern = new RegExp(`^${expectedId}(?:-[a-z0-9][a-z0-9-]*)?\\.md$`, "i");
  const paths = git(root, ["ls-tree", "-r", "--name-only", commit, "--", directory])
    .split(/\r?\n/)
    .filter((path) => path.startsWith(`${directory}/`))
    .filter((path) => filenamePattern.test(path.slice(directory.length + 1)));
  if (paths.length !== 1) throw new Error(`expected one committed ${kind} ${expectedId}; found ${paths.length}`);
  return { fields: committedDoc(root, commit, paths[0], expectedId, kind), path: paths[0] };
}

export function inspectCommittedTask(root, commit, rawTaskId, gameId, { requireEligible = true } = {}) {
  const taskId = normalizeTaskId(rawTaskId);
  const prefix = ".ai_studio/taskboard/items/active";
  const paths = git(root, ["ls-tree", "-r", "--name-only", commit, "--", prefix])
    .split(/\r?\n/)
    .filter((path) => path.startsWith(`${prefix}/`))
    .filter((path) => new RegExp(`^${taskId}(?:-[a-z0-9][a-z0-9-]*)?\\.md$`, "i").test(path.slice(prefix.length + 1)));
  if (paths.length !== 1) throw new Error(`expected one committed active task ${taskId}; found ${paths.length}`);
  const task = committedDoc(root, commit, paths[0], taskId, "task");
  if (requireEligible && !ELIGIBLE_TASK_STATUSES.has(task.status)) {
    throw new Error(`task ${taskId} status '${task.status || "missing"}' is not eligible for implementation`);
  }
  if (!PROJECT_ID_PATTERN.test(String(task.project || "")) || !EPIC_ID_PATTERN.test(String(task.epic || ""))) {
    throw new Error(`task ${taskId} must reference a project and epic`);
  }
  const project = committedDocById(root, commit, ".ai_studio/taskboard/items/projects", task.project, "project").fields;
  const epic = committedDocById(root, commit, ".ai_studio/taskboard/items/epics", task.epic, "epic").fields;
  if (epic.project !== task.project) throw new Error(`task ${taskId} epic belongs to another project`);
  if (project.kind !== "game" || project.target !== `games/private/${gameId}`) {
    throw new Error(`task ${taskId} project does not own private game ${gameId}`);
  }
  let counters;
  try {
    counters = JSON.parse(committedText(root, commit, ".ai_studio/taskboard/items/.counters.json"));
  } catch {
    throw new Error("committed Taskboard counter is missing or malformed");
  }
  const number = Number(taskId.slice(1));
  if (!Number.isInteger(counters.T) || counters.T < number) {
    throw new Error(`committed Taskboard counter T must cover ${taskId}`);
  }
  return { id: taskId, status: task.status, project: task.project, epic: task.epic, path: paths[0] };
}

function atomicWriteJson(path, value) {
  mkdirSync(dirname(path), { recursive: true });
  const temporary = `${path}.${process.pid}.${randomUUID()}.tmp`;
  writeFileSync(temporary, `${JSON.stringify(value, null, 2)}\n`, "utf8");
  renameSync(temporary, path);
}

function readJson(path, label) {
  try {
    return JSON.parse(readFileSync(path, "utf8").replace(/^\uFEFF/, ""));
  } catch (error) {
    throw new Error(`${label}: ${error.message}`);
  }
}

function assertPhysicalDirectory(path, label) {
  if (!existsSync(path)) return;
  const stat = lstatSync(path);
  if (!stat.isDirectory() || stat.isSymbolicLink()) throw new Error(`${label} must be a physical directory`);
}

function canonicalPhysicalPath(path, label) {
  const requested = resolve(path);
  let cursor = requested;
  while (true) {
    if (existsSync(cursor) && lstatSync(cursor).isSymbolicLink()) {
      throw new Error(`${label} path contains a link or reparse point: ${cursor}`);
    }
    const parent = dirname(cursor);
    if (parent === cursor) break;
    cursor = parent;
  }
  assertPhysicalDirectory(requested, label);
  return nativeLongPath(requested);
}

// A path that does not exist yet still gets its existing ancestor's long form,
// so it compares equal to the same path once created (8.3 short names differ).
function nativeLongPath(path) {
  if (existsSync(path)) return realpathSync.native(path);
  const parent = dirname(path);
  return parent === path ? path : join(nativeLongPath(parent), basename(path));
}

function assertDirectChild(base, target, label) {
  const child = relative(resolve(base), resolve(target));
  if (!child || child === ".." || child.startsWith(`..${sep}`) || child.includes(sep)) {
    throw new Error(`${label} must be a direct child of the workspace base`);
  }
}

function registryPaths(base, name) {
  const registry = join(base, ".feature-workspaces");
  return {
    registry,
    activeDir: join(registry, "active"),
    tombstoneDir: join(registry, "tombstones"),
    active: join(registry, "active", `${name}.json`),
    tombstone: join(registry, "tombstones", `${name}.json`),
    lock: join(registry, "lock"),
  };
}

function assertRegistryLayout(paths) {
  for (const [path, label] of [
    [paths.registry, "workspace registry"],
    [paths.activeDir, "workspace active registry"],
    [paths.tombstoneDir, "workspace tombstone registry"],
    [paths.lock, "workspace registry lock"],
  ]) {
    if (existsSync(path)) assertPhysicalDirectory(path, label);
  }
}

function delay(milliseconds) {
  return new Promise((resolveDelay) => setTimeout(resolveDelay, milliseconds));
}

async function acquireRegistryLock(base, { allowStale = false, timeoutMs = 5000 } = {}) {
  const paths = registryPaths(base, "unused");
  assertRegistryLayout(paths);
  mkdirSync(paths.registry, { recursive: true });
  assertPhysicalDirectory(paths.registry, "workspace registry");
  const createLock = () => mkdirSync(paths.lock);
  const startedAt = Date.now();
  while (true) {
    try {
      createLock();
      break;
    } catch (error) {
      if (error.code !== "EEXIST") throw error;
      let owner;
      try { owner = readJson(join(paths.lock, "owner.json"), "workspace registry lock"); }
      catch {
        if (Date.now() - startedAt >= timeoutMs) {
          throw new Error(`workspace registry is locked with ambiguous ownership: ${paths.lock}`);
        }
        await delay(50);
        continue;
      }
      let alive = true;
      if (owner.hostname === hostname() && Number.isInteger(owner.pid) && owner.pid > 0) {
        try { process.kill(owner.pid, 0); }
        catch (probeError) { alive = probeError.code !== "ESRCH"; }
      }
      if (!alive && owner.hostname === hostname()) {
        if (!allowStale) throw new Error(`workspace registry has a stale lock; run recover for its workspace`);
        assertPhysicalDirectory(paths.lock, "workspace registry lock");
        const currentOwner = readJson(join(paths.lock, "owner.json"), "workspace registry lock");
        if (JSON.stringify(currentOwner) !== JSON.stringify(owner)) continue;
        rmSync(paths.lock, { recursive: true, force: true });
        continue;
      }
      if (Date.now() - startedAt >= timeoutMs) {
        throw new Error(`workspace registry is locked by ${owner.hostname || "unknown"}:${owner.pid || "unknown"}`);
      }
      await delay(50);
    }
  }
  const operationId = randomUUID();
  atomicWriteJson(join(paths.lock, "owner.json"), {
    operationId,
    pid: process.pid,
    hostname: hostname(),
    createdAt: new Date().toISOString(),
  });
  return () => {
    if (!existsSync(paths.lock)) return;
    assertPhysicalDirectory(paths.lock, "workspace registry lock");
    const owner = readJson(join(paths.lock, "owner.json"), "workspace registry lock");
    if (owner.operationId !== operationId) throw new Error("workspace registry lock ownership changed before release");
    rmSync(paths.lock, { recursive: true, force: true });
  };
}

function liveRecords(base) {
  const activeDir = registryPaths(base, "unused").activeDir;
  if (!existsSync(activeDir)) return [];
  assertPhysicalDirectory(activeDir, "workspace active registry");
  return readdirSync(activeDir)
    .filter((name) => name.endsWith(".json"))
    .map((name) => readJson(join(activeDir, name), `active record ${name}`));
}

function portAvailable(port) {
  return new Promise((resolveAvailability) => {
    const server = createServer();
    server.unref();
    server.once("error", () => resolveAvailability(false));
    server.listen({ host: "127.0.0.1", port, exclusive: true }, () => {
      server.close(() => resolveAvailability(true));
    });
  });
}

// Another session's availability probe binds a port for an instant; only a process that keeps it is an owner.
async function portsBecomeFree(ports, timeoutMs = 1000) {
  const deadline = Date.now() + timeoutMs;
  for (const port of ports) {
    while (!(await portAvailable(port))) {
      if (Date.now() >= deadline) return false;
      await delay(50);
    }
  }
  return true;
}

async function allocatePort(base, requested, range, field) {
  const leased = new Set(liveRecords(base)
    .filter((record) => record.portsReleased !== true)
    .flatMap((record) => [record.ports?.devapi, record.ports?.web])
    .filter(Number.isInteger));
  const candidates = requested === undefined
    ? Array.from({ length: range[1] - range[0] + 1 }, (_, index) => range[0] + index)
    : [normalizePort(requested, `${field} port`)];
  for (const port of candidates) {
    if (!leased.has(port) && await portAvailable(port)) return port;
  }
  throw new Error(`no available ${field} port`);
}

function engineGitlink(root, commit) {
  const output = git(root, ["ls-tree", commit, "--", "external/neotolis-engine"]);
  const match = output.match(/^160000 commit ([0-9a-f]{40,64})\t/);
  if (!match) throw new Error("Studio commit has no external/neotolis-engine gitlink");
  return match[1];
}

function manifestRecord(manifest) {
  return {
    ...manifest,
    schema: FEATURE_WORKSPACE_RECORD_SCHEMA,
    manifestSchema: manifest.schema,
  };
}

function updateTransaction(manifestPath, activePath, manifest, step) {
  if (step && !manifest.completedSteps.includes(step)) manifest.completedSteps.push(step);
  atomicWriteJson(manifestPath, manifest);
  atomicWriteJson(activePath, manifestRecord(manifest));
}

function injectCrash(input, point) {
  if (input.crashAt !== point) return;
  const error = new Error(`injected crash at ${point}`);
  error.simulatedCrash = true;
  throw error;
}

function discoverPrivateGame(studioRoot, gameId) {
  const mounts = listGameMounts(studioRoot, { activeGameId: gameId, warnings: [] });
  const mount = mounts.find((candidate) => candidate.id === gameId && candidate.visibility === "private");
  if (!mount) throw new Error(`private game '${gameId}' is not mounted in this Studio`);
  return realpathSync.native(join(studioRoot, mount.root));
}

function validateCreatedWorkspace(studioWorktree, gameId, taskId, { requireEligible = true } = {}) {
  const preflight = runPrivateGamePreflight(studioWorktree, { activeGameId: gameId });
  if (!preflight.ok) throw new Error(`private game preflight failed: ${preflight.violations[0]?.reason || "unknown violation"}`);
  const store = selectTaskboardStore(studioWorktree, { activeGameId: gameId });
  const problems = validateTaskboardStoresDetailed(studioWorktree, [store]);
  if (problems.length) throw new Error(`Taskboard validation failed: ${problems[0].message || problems[0]}`);
  if (taskId == null) return;
  const task = inspectCommittedTask(
    join(studioWorktree, "games/private", gameId),
    "HEAD",
    taskId,
    gameId,
    { requireEligible },
  );
  if (task.id !== taskId) throw new Error(`workspace task ${taskId} is missing`);
}

function sourcePythonBootstrap(studioRoot) {
  const configPath = join(studioRoot, ".venv", "pyvenv.cfg");
  if (!existsSync(configPath)) return null;
  const fields = new Map(readFileSync(configPath, "utf8")
    .split(/\r?\n/)
    .map((line) => line.split(/\s*=\s*/, 2))
    .filter((parts) => parts.length === 2)
    .map(([key, value]) => [key.trim().toLowerCase(), value.trim()]));
  const executable = fields.get("executable");
  const home = fields.get("home");
  const candidates = [
    home && join(home, process.platform === "win32" ? "python.exe" : "python3"),
    home && process.platform !== "win32" && join(home, "python"),
    executable,
  ].filter(Boolean).map((candidate) => resolve(candidate));
  const basePython = candidates.find((candidate) => existsSync(candidate) && statSync(candidate).isFile());
  if (!basePython) throw new Error(`source Studio Python base executable is unavailable: ${configPath}`);
  return { basePython: realpathSync.native(basePython) };
}

function pythonCommandError(error) {
  const lines = `${error?.stderr || ""}\n${error?.message || ""}`.trim().split(/\r?\n/).filter(Boolean);
  return lines.findLast((line) => line.startsWith("Error:")) || lines.at(-1) || "unknown Python setup failure";
}

function inspectWorkspacePython(contract, studioWorktree) {
  if (!contract?.required) return { required: false, state: contract?.state === "deferred" ? "deferred" : "not-configured" };
  const venvRoot = join(studioWorktree, ".venv");
  const interpreter = join(venvRoot, process.platform === "win32" ? "Scripts/python.exe" : "bin/python");
  if (!existsSync(join(venvRoot, "pyvenv.cfg")) || !existsSync(interpreter)) {
    return { required: true, state: "missing", error: `Python environment is missing at ${venvRoot}` };
  }
  try {
    const output = execFileSync(process.execPath, ["ai_studio/dev_environment/python_check.mjs"], {
      cwd: studioWorktree,
      encoding: "utf8",
      maxBuffer: 16 * 1024 * 1024,
      stdio: ["ignore", "pipe", "pipe"],
    }).trim();
    const details = output ? JSON.parse(output.split(/\r?\n/).at(-1)) : {};
    return { required: true, state: "ready", details };
  } catch (error) {
    return { required: true, state: "invalid", error: pythonCommandError(error) };
  }
}

function prepareWorkspacePython(sourceStudioRoot, studioWorktree, { ownPackages }) {
  const bootstrap = sourcePythonBootstrap(sourceStudioRoot);
  if (!bootstrap) return { required: false, state: "not-configured" };
  execFileSync(process.execPath, [
    "ai_studio/dev_environment/python_setup.mjs",
    "--base-python", bootstrap.basePython,
    ...(ownPackages ? ["--own-packages"] : ["--share-from", sourceStudioRoot]),
  ], {
    cwd: studioWorktree,
    encoding: "utf8",
    maxBuffer: 64 * 1024 * 1024,
    stdio: ["ignore", "pipe", "pipe"],
  });
  const status = inspectWorkspacePython({ required: true }, studioWorktree);
  if (status.state !== "ready") throw new Error(status.error || "workspace Python setup did not validate");
  return { ...status, packages: ownPackages ? "own" : "shared" };
}

function rollbackCreate(manifest, manifestPath, activePath) {
  const errors = [];
  if (existsSync(manifest.gameWorktree)) {
    try { git(manifest.sourceGameRoot, ["worktree", "remove", manifest.gameWorktree]); }
    catch (error) { errors.push(`game worktree: ${error.message}`); }
  }
  if (errors.length) return errors;
  // The game branch is this run's own leftover only while it still points at
  // the source commit; a branch that moved carries work and stays.
  if (manifest.gameBranch && gitSucceeds(manifest.sourceGameRoot, ["show-ref", "--verify", "--quiet", `refs/heads/${manifest.gameBranch}`])) {
    try {
      if (git(manifest.sourceGameRoot, ["rev-parse", manifest.gameBranch]) === manifest.sourceGameCommit) {
        git(manifest.sourceGameRoot, ["branch", "-D", manifest.gameBranch]);
      }
    } catch (error) { errors.push(`game branch: ${error.message}`); }
  }
  if (errors.length) return errors;
  if (existsSync(join(manifest.studioWorktree, "external/neotolis-engine"))) {
    try { deinitializeEngine(manifest.studioWorktree); }
    catch (error) { errors.push(`engine submodule: ${error.message}`); }
  }
  if (errors.length) return errors;
  if (existsSync(manifest.studioWorktree)) {
    try { git(manifest.sourceStudioRoot, ["worktree", "remove", "--force", manifest.studioWorktree]); }
    catch (error) { errors.push(`Studio worktree: ${error.message}`); }
  }
  if (!errors.length) {
    if (existsSync(manifestPath)) rmSync(manifestPath);
    const workspaceRoot = dirname(manifestPath);
    if (existsSync(workspaceRoot)) rmdirSync(workspaceRoot);
    if (existsSync(activePath)) rmSync(activePath);
  }
  return errors;
}

const ART_MASTERS = "art-source/binary/";

// Art masters are gigabytes that code never reads: they stay Git LFS pointers. The filters are switched off for this one
// command, so the repository the worktrees share keeps its configuration.
function addGameWorktree(sourceGameRoot, gameWorktree, branch, commit, { withArt }) {
  const add = ["worktree", "add", "-b", branch, gameWorktree, commit];
  if (withArt || !git(sourceGameRoot, ["ls-tree", "-r", "--name-only", commit, "--", ART_MASTERS])) return git(sourceGameRoot, add);
  git(sourceGameRoot, ["-c", "filter.lfs.smudge=cat", "-c", "filter.lfs.process=", "-c", "filter.lfs.required=false", ...add]);
  const needed = git(gameWorktree, ["lfs", "ls-files", "--name-only"]).split(/\r?\n/).filter((path) => path && !path.startsWith(ART_MASTERS));
  if (needed.length) git(gameWorktree, ["lfs", "checkout", "--", ...needed]);
}

export async function createFeatureWorkspace(input) {
  const name = normalizeWorkspaceName(input.name);
  // A workspace without a card is for exploration: its branch carries no Taskboard id and
  // nothing merges from it into the integration branch without a card first.
  const taskId = input.task == null ? null : normalizeTaskId(input.task);
  const gameId = normalizeGameId(input.game);
  const studioRoot = realpathSync.native(resolve(input.root || process.cwd()));
  const base = canonicalPhysicalPath(input.base || defaultWorkspaceBase(studioRoot), "workspace base");
  if (base === studioRoot) throw new Error("workspace base cannot be the Studio root");
  mkdirSync(base, { recursive: true });
  const workspaceRoot = join(base, name);
  assertDirectChild(base, workspaceRoot, "workspace path");
  if (existsSync(workspaceRoot)) throw new Error(`workspace '${name}' already exists`);

  const sourceGameRoot = discoverPrivateGame(studioRoot, gameId);
  const studio = inspectRepository(studioRoot, { label: "source Studio" });
  const game = inspectRepository(sourceGameRoot, { requireAttached: true, label: "source game" });
  if (taskId) inspectCommittedTask(sourceGameRoot, game.commit, taskId, gameId);
  const engineCommit = engineGitlink(studioRoot, studio.commit);
  const sourceEngineRoot = realpathSync.native(join(studioRoot, "external/neotolis-engine"));
  if (!gitSucceeds(sourceEngineRoot, ["cat-file", "-e", `${engineCommit}^{commit}`])) {
    throw new Error(`engine object ${engineCommit} is unavailable locally`);
  }

  const branch = input.branch
    ? String(input.branch).trim()
    : taskId ? `agent/${taskId.toLowerCase()}-${name}` : `agent/${name}`;
  if (taskId) {
    if (!/^agent\/t\d{4,}-[a-z0-9][a-z0-9-]{0,63}$/.test(branch)) throw new Error("game branch must use agent/t####-name with allocator rollover digits");
  } else if (!/^agent\/(?!t\d{4,}-)[a-z0-9][a-z0-9-]{0,63}$/.test(branch)) {
    throw new Error("an exploration branch must use agent/name without a task id");
  }
  if (gitSucceeds(sourceGameRoot, ["show-ref", "--verify", "--quiet", `refs/heads/${branch}`])) {
    throw new Error(`game branch '${branch}' already exists`);
  }

  const releaseLock = await acquireRegistryLock(base, { timeoutMs: input.lockTimeoutMs ?? 5000 });
  const paths = registryPaths(base, name);
  let manifest;
  let manifestPath;
  try {
    if (existsSync(paths.active) || existsSync(paths.tombstone)) throw new Error(`workspace name '${name}' is already registered`);
    const duplicate = taskId
      ? liveRecords(base).find((record) => record.gameId === gameId && record.taskId === taskId)
      : null;
    if (duplicate) throw new Error(`${gameId}:${taskId} is already assigned to workspace '${duplicate.name}'`);
    const ports = {
      devapi: await allocatePort(base, input.devapiPort, [17900, 17999], "devapi"),
      web: await allocatePort(base, input.webPort, [5190, 5290], "web"),
    };
    if (ports.devapi === ports.web) throw new Error("DevAPI and web ports must be different");
    const studioWorktree = join(workspaceRoot, "studio");
    const gameWorktree = join(studioWorktree, "games", "private", gameId);
    manifestPath = join(workspaceRoot, "workspace.json");
    manifest = {
      schema: FEATURE_WORKSPACE_SCHEMA,
      state: "creating",
      transactionMode: "create",
      operationId: randomUUID(),
      name,
      taskId,
      gameId,
      createdAt: new Date().toISOString(),
      sourceStudioRoot: studio.root,
      sourceStudioCommit: studio.commit,
      sourceGameRoot: game.root,
      sourceGameCommit: game.commit,
      integrationRef: game.ref,
      integrationTipAtCreate: game.commit,
      studioWorktree,
      gameWorktree,
      gameBranch: branch,
      ports,
      sourceDirty: { studio: studio.dirty, game: game.dirty },
      ownership: {
        studioCommonGitDir: resolve(studioRoot, git(studioRoot, ["rev-parse", "--git-common-dir"])),
        gameCommonGitDir: resolve(sourceGameRoot, git(sourceGameRoot, ["rev-parse", "--git-common-dir"])),
        engineGitlink: engineCommit,
      },
      completedSteps: [],
    };
    mkdirSync(paths.activeDir, { recursive: true });
    mkdirSync(paths.tombstoneDir, { recursive: true });
    injectCrash(input, "before-active-record");
    atomicWriteJson(paths.active, manifestRecord(manifest));
    injectCrash(input, "after-active-record");
    mkdirSync(workspaceRoot);
    injectCrash(input, "after-workspace-directory");
    updateTransaction(manifestPath, paths.active, manifest, "manifest-published");
    injectCrash(input, "after-manifest");

    git(studioRoot, ["worktree", "add", "--detach", studioWorktree, studio.commit]);
    updateTransaction(manifestPath, paths.active, manifest, "studio-worktree-added");
    injectCrash(input, "after-studio-worktree");
    try {
      manifest.python = prepareWorkspacePython(studioRoot, studioWorktree, { ownPackages: input.python === true });
    } catch (error) {
      throw new Error(`workspace Python setup failed: ${pythonCommandError(error)}`);
    }
    updateTransaction(manifestPath, paths.active, manifest, "python-prepared");
    git(studioWorktree, [
      "-c", "protocol.file.allow=always",
      "-c", `submodule.external/neotolis-engine.url=${sourceEngineRoot.replace(/\\/g, "/")}`,
      "submodule", "update", "--init", "--checkout", "--no-fetch",
      "--reference", sourceEngineRoot,
      "--", "external/neotolis-engine",
    ], { env: { ...process.env, GIT_LFS_SKIP_SMUDGE: "1" } });
    updateTransaction(manifestPath, paths.active, manifest, "engine-initialized");
    injectCrash(input, "after-engine");
    mkdirSync(join(studioWorktree, "games", "private"), { recursive: true });
    addGameWorktree(sourceGameRoot, gameWorktree, branch, game.commit, { withArt: input.withArt === true });
    updateTransaction(manifestPath, paths.active, manifest, "game-worktree-added");
    injectCrash(input, "after-game-worktree");
    validateCreatedWorkspace(studioWorktree, gameId, taskId);
    injectCrash(input, "before-ready");
    manifest.state = "ready";
    manifest.transactionMode = null;
    updateTransaction(manifestPath, paths.active, manifest, "validated");
    return manifest;
  } catch (error) {
    if (error.simulatedCrash) throw error;
    if (manifest) {
      const rollbackErrors = rollbackCreate(manifest, manifestPath, paths.active);
      if (rollbackErrors.length) {
        manifest.state = "recovery-required";
        manifest.recoveryErrors = rollbackErrors;
        if (manifestPath && existsSync(dirname(manifestPath))) atomicWriteJson(manifestPath, manifest);
        atomicWriteJson(paths.active, manifestRecord(manifest));
        throw new Error(`${error.message}; rollback incomplete: ${rollbackErrors.join("; ")}`);
      }
    }
    throw error;
  } finally {
    releaseLock();
  }
}

function comparablePath(value) {
  const normalized = resolve(String(value || "")).replace(/\\/g, "/").replace(/\/+$/, "");
  return process.platform === "win32" ? normalized.toLowerCase() : normalized;
}

function derivedWorkspace(base, name) {
  const normalizedName = normalizeWorkspaceName(name);
  const canonicalBase = canonicalPhysicalPath(base, "workspace base");
  const root = join(canonicalBase, normalizedName);
  assertDirectChild(canonicalBase, root, "workspace path");
  return {
    base: canonicalBase,
    name: normalizedName,
    root,
    manifestPath: join(root, "workspace.json"),
    studioWorktree: join(root, "studio"),
    paths: registryPaths(canonicalBase, normalizedName),
  };
}

function loadWorkspaceAuthority(base, name) {
  const derived = derivedWorkspace(base, name);
  assertRegistryLayout(derived.paths);
  if (existsSync(derived.paths.active)) {
    const record = readJson(derived.paths.active, `active workspace ${derived.name}`);
    if (record.schema !== FEATURE_WORKSPACE_RECORD_SCHEMA) throw new Error("active workspace record schema is invalid");
    return { ...derived, record, removed: false };
  }
  if (existsSync(derived.paths.tombstone)) {
    const record = readJson(derived.paths.tombstone, `workspace tombstone ${derived.name}`);
    return { ...derived, record, removed: true };
  }
  throw new Error(`workspace '${derived.name}' is not registered`);
}

function assertOwnedPaths(authority, { allowMissing = false } = {}) {
  normalizeGameId(authority.record.gameId);
  if (authority.record.taskId != null) normalizeTaskId(authority.record.taskId);
  const expectedGame = join(authority.studioWorktree, "games", "private", authority.record.gameId);
  const comparisons = [
    [authority.record.name, authority.name, "name"],
    [authority.record.studioWorktree, authority.studioWorktree, "Studio worktree"],
    [authority.record.gameWorktree, expectedGame, "game worktree"],
  ];
  for (const [actual, expected, label] of comparisons) {
    const equal = label === "name"
      ? String(actual).toLowerCase() === String(expected).toLowerCase()
      : comparablePath(actual) === comparablePath(expected);
    if (!equal) throw new Error(`${label} does not match the registry-owned path`);
  }
  for (const [path, label] of [
    [authority.root, "workspace"],
    [authority.studioWorktree, "Studio worktree"],
    [expectedGame, "game worktree"],
  ]) {
    if (!allowMissing || existsSync(path)) assertPhysicalDirectory(path, label);
  }
  return expectedGame;
}

function registeredWorktree(repo, worktree) {
  const wanted = comparablePath(worktree);
  const lines = git(repo, ["worktree", "list", "--porcelain"]).split(/\r?\n/);
  return lines.some((line) => line.startsWith("worktree ") && comparablePath(line.slice(9)) === wanted);
}

function dirtyCount(dirty) {
  return dirty.staged + dirty.unstaged + dirty.untracked;
}

function lockDiagnostics(base) {
  const lock = registryPaths(base, "unused").lock;
  if (!existsSync(lock)) return null;
  try { return { path: lock, owner: readJson(join(lock, "owner.json"), "workspace registry lock") }; }
  catch (error) { return { path: lock, error: error.message }; }
}

function commonGitDir(root) {
  return realpathSync.native(resolve(root, git(root, ["rev-parse", "--git-common-dir"])));
}

function assertSourceIdentity(record) {
  assertPhysicalDirectory(record.sourceStudioRoot, "source Studio root");
  assertPhysicalDirectory(record.sourceGameRoot, "source game root");
  if (comparablePath(commonGitDir(record.sourceStudioRoot)) !== comparablePath(record.ownership?.studioCommonGitDir)) {
    throw new Error("source Studio common Git directory does not match workspace ownership");
  }
  if (comparablePath(commonGitDir(record.sourceGameRoot)) !== comparablePath(record.ownership?.gameCommonGitDir)) {
    throw new Error("source game common Git directory does not match workspace ownership");
  }
}

function ignoredPaths(root) {
  return git(root, ["ls-files", "--others", "-i", "--exclude-standard", "-z"], { trim: false })
    .split("\0")
    .filter(Boolean)
    .map((path) => path.replace(/\\/g, "/"));
}

const REPRODUCIBLE_TOP_LEVEL = new Set(["build", "tmp", "out", ".cache", ".vite", ".venv"]);
const REPRODUCIBLE_ANY_DEPTH = new Set(["__pycache__", "build"]);
const REPRODUCIBLE_NESTED = [["src", "generated"], ["release", "artifacts"]];
// Evidence and restricted assets cannot be regenerated; a workspace copy goes only when the source holds the same bytes.
const SOURCE_MIRRORED_NESTED = [[".ai_studio", "evidence"], ["assets", "restricted"]];

function nestedDirectoryIndex(segments, pairs) {
  for (let index = 1; index < segments.length - 1; index += 1) {
    if (pairs.some(([parent, child]) => segments[index - 1] === parent && segments[index] === child)) return index;
  }
  return -1;
}

function reproducibleDirectoryIndex(segments) {
  if (REPRODUCIBLE_TOP_LEVEL.has(segments[0]) || segments[0].startsWith("cmake-build-")) return 0;
  for (let index = 0; index < segments.length - 1; index += 1) {
    if (REPRODUCIBLE_ANY_DEPTH.has(segments[index]) || segments[index].startsWith("cmake-build-")) return index;
  }
  return nestedDirectoryIndex(segments, REPRODUCIBLE_NESTED);
}

function pathWithin(parent, child) {
  const parentPath = comparablePath(parent);
  const childPath = comparablePath(child);
  return childPath === parentPath || childPath.startsWith(`${parentPath}/`);
}

// lstat checks only the last component; a junctioned parent would let a delete or comparison reach outside the tree.
function physicallyWithin(root, path) {
  return pathWithin(realpathSync.native(root), realpathSync.native(path));
}

function identicalSourceCopy(root, path, sourcePath) {
  if (!existsSync(sourcePath) || !physicallyWithin(root, path)) return false;
  if (comparablePath(realpathSync.native(path)) === comparablePath(realpathSync.native(sourcePath))) return false;
  const copy = lstatSync(path);
  const source = lstatSync(sourcePath);
  if (!copy.isFile() || !source.isFile() || copy.size !== source.size) return false;
  return readFileSync(path).equals(readFileSync(sourcePath));
}

function assertRemovableTarget(root, target) {
  if (!physicallyWithin(root, target)) throw new Error(`ignored output resolves outside its worktree: ${target}`);
}

function planIgnoredCleanup(root, { protectedRoots = [], sourceRoot = null } = {}) {
  const plan = { root, directories: new Map(), mirroredFiles: [], unknown: [] };
  for (const ignored of ignoredPaths(root)) {
    const absolute = resolve(root, ignored);
    const child = relative(resolve(root), absolute);
    if (!child || child === ".." || child.startsWith(`..${sep}`)) throw new Error("ignored path escapes its repository");
    if (protectedRoots.some((item) => pathWithin(item, absolute) || pathWithin(absolute, item))) continue;
    const segments = child.split(/[\\/]/);
    if (nestedDirectoryIndex(segments, SOURCE_MIRRORED_NESTED) >= 0) {
      if (sourceRoot && identicalSourceCopy(root, absolute, resolve(sourceRoot, child))) plan.mirroredFiles.push(absolute);
      else plan.unknown.push(ignored);
      continue;
    }
    const index = reproducibleDirectoryIndex(segments);
    const directory = index < 0 ? null : join(root, ...segments.slice(0, index + 1));
    if (!directory || protectedRoots.some((item) => pathWithin(directory, item))) {
      plan.unknown.push(ignored);
      continue;
    }
    if (!plan.directories.has(directory)) plan.directories.set(directory, []);
    plan.directories.get(directory).push(absolute);
  }
  return plan;
}

function applyIgnoredCleanup(plan) {
  for (const [directory, files] of plan.directories) {
    if (!existsSync(directory)) continue;
    const venv = basename(directory) === ".venv" && dirname(directory) === plan.root;
    // A generated directory that also holds tracked files keeps them, so a non-forced worktree removal still sees a clean tree.
    const tracked = git(plan.root, ["ls-files", "-z", "--", relative(plan.root, directory).replace(/\\/g, "/")], { trim: false });
    if (venv) assertPhysicalDirectory(directory, "generated .venv");
    for (const target of tracked ? files : [directory]) {
      if (!lstatSync(target, { throwIfNoEntry: false })) continue;
      assertRemovableTarget(plan.root, dirname(target));
      if (!venv) assertNoLinksRecursively(target);
      assertRemovableTarget(plan.root, target);
      rmSync(target, { recursive: true, force: true });
    }
  }
  for (const file of plan.mirroredFiles) {
    assertNoLinksRecursively(file);
    assertRemovableTarget(plan.root, file);
    rmSync(file, { force: true });
  }
}

function assertNoLinksRecursively(path) {
  const stat = lstatSync(path);
  if (stat.isSymbolicLink()) throw new Error(`ignored output is a link or reparse point: ${path}`);
  if (!stat.isDirectory()) return;
  for (const entry of readdirSync(path)) assertNoLinksRecursively(join(path, entry));
}

function planOwnedIgnored(authority, record, safety) {
  const plans = [];
  if (existsSync(safety.gameWorktree)) {
    plans.push(planIgnoredCleanup(safety.gameWorktree, { sourceRoot: record.sourceGameRoot }));
  }
  if (existsSync(join(safety.engineRoot, ".git"))) plans.push(planIgnoredCleanup(safety.engineRoot));
  if (existsSync(authority.studioWorktree)) {
    plans.push(planIgnoredCleanup(authority.studioWorktree, {
      protectedRoots: [safety.gameWorktree, safety.engineRoot],
      sourceRoot: record.sourceStudioRoot,
    }));
  }
  const unknown = plans.flatMap((plan) => plan.unknown);
  if (unknown.length) throw new Error(`unknown ignored data would be removed: ${unknown.slice(0, 3).join(", ")}`);
  return plans;
}

function cleanOwnedIgnored(authority, record, safety) {
  for (const plan of planOwnedIgnored(authority, record, safety)) applyIgnoredCleanup(plan);
}

function reachableFromRefs(repo, commit) {
  try {
    return git(repo, ["for-each-ref", "--count=1", "--format=%(refname)", "--contains", commit, "refs/heads", "refs/remotes"]) !== "";
  } catch {
    return false;
  }
}

// The workspace engine is its own clone whose objects live in the Studio worktree admin directory, which removal
// deletes; a commit is safe only when the source engine repository already holds it.
function engineCommitKept(record, commit) {
  if (commit === record.ownership.engineGitlink) return true;
  return gitSucceeds(join(record.sourceStudioRoot, "external/neotolis-engine"), ["cat-file", "-e", `${commit}^{commit}`]);
}

function assertEngineCommitsKept(record, engineRoot, head, gitDirArgs = []) {
  if (!engineCommitKept(record, head)) throw new Error("engine HEAD is not in the source engine repository; removal refused");
  const tips = git(engineRoot, [...gitDirArgs, "for-each-ref", "--format=%(objectname) %(refname)", "refs/heads", "refs/tags", "refs/stash"])
    .split(/\r?\n/)
    .filter(Boolean)
    .map((line) => line.split(" "));
  const lost = tips.find(([object]) => !engineCommitKept(record, git(engineRoot, [...gitDirArgs, "rev-parse", `${object}^{commit}`])));
  if (lost) throw new Error(`engine ${lost[1]} is not in the source engine repository; removal refused`);
}

function assertRemovalSafety(authority, record) {
  const gameWorktree = assertOwnedPaths({ ...authority, record }, { allowMissing: true });
  assertSourceIdentity(record);
  const engineRoot = join(authority.studioWorktree, "external/neotolis-engine");
  if (existsSync(authority.studioWorktree)) {
    if (!registeredWorktree(record.sourceStudioRoot, authority.studioWorktree)) throw new Error("Studio worktree ownership mismatch");
    const studio = inspectRepository(authority.studioWorktree, { label: "workspace Studio worktree" });
    // A Studio worktree may move to newer commits; it is safe to drop while every commit stays on a shared branch.
    if (studio.commit !== record.sourceStudioCommit && !reachableFromRefs(record.sourceStudioRoot, studio.commit)) {
      throw new Error("Studio worktree commit is not on any source Studio branch; removal refused");
    }
    if (dirtyCount(studio.dirty)) throw new Error("Studio worktree is dirty; removal refused");
  }
  if (existsSync(gameWorktree)) {
    if (!registeredWorktree(record.sourceGameRoot, gameWorktree)) throw new Error("game worktree ownership mismatch");
    const game = inspectRepository(gameWorktree, { label: "workspace game worktree" });
    if (game.ref) {
      if (game.ref !== `refs/heads/${record.gameBranch}`) throw new Error("game branch ownership mismatch");
      if (!gitSucceeds(gameWorktree, ["merge-base", "--is-ancestor", record.sourceGameCommit, "HEAD"])) {
        throw new Error("game worktree no longer descends from its recorded source commit");
      }
    } else if (!reachableFromRefs(record.sourceGameRoot, game.commit)) {
      throw new Error("detached game worktree commit is not on any source game branch; removal refused");
    }
    if (dirtyCount(game.dirty)) throw new Error("game worktree is dirty; removal refused");
  }
  if (existsSync(join(engineRoot, ".git"))) {
    const engine = inspectRepository(engineRoot, { label: "workspace engine" });
    assertEngineCommitsKept(record, engineRoot, engine.commit);
    if (dirtyCount(engine.dirty)) throw new Error("engine worktree is dirty; removal refused");
  }
  return { gameWorktree, engineRoot };
}

function branchMerged(repo, branch, integrationRef) {
  if (gitSucceeds(repo, ["merge-base", "--is-ancestor", branch, integrationRef])) return "ancestor";
  try {
    const unmatched = git(repo, ["cherry", integrationRef, branch]).split(/\r?\n/).filter((line) => line.startsWith("+"));
    return unmatched.length ? null : "patch-equivalent";
  } catch {
    return null;
  }
}

function assertManifestMatchesRecord(authority, record) {
  if (!existsSync(authority.manifestPath)) return;
  const manifest = readJson(authority.manifestPath, `workspace manifest ${authority.name}`);
  if (manifest.schema !== FEATURE_WORKSPACE_SCHEMA) throw new Error("workspace manifest schema is invalid");
  for (const key of [
    "operationId", "name", "taskId", "gameId", "sourceStudioRoot", "sourceStudioCommit",
    "sourceGameRoot", "sourceGameCommit", "studioWorktree", "gameWorktree", "gameBranch",
  ]) {
    const actual = key.endsWith("Root") || key.endsWith("Worktree")
      ? comparablePath(manifest[key])
      : String(manifest[key]);
    const expected = key.endsWith("Root") || key.endsWith("Worktree")
      ? comparablePath(record[key])
      : String(record[key]);
    if (actual !== expected) throw new Error(`workspace manifest and active record disagree on ${key}`);
  }
}

export async function listFeatureWorkspaces({ base }) {
  const canonicalBase = canonicalPhysicalPath(base, "workspace base");
  return Promise.all(liveRecords(canonicalBase).map(async (record) => {
    const row = {
      name: record.name,
      state: record.state,
      taskId: record.taskId,
      gameId: record.gameId,
      gameBranch: record.gameBranch,
      sourceCommits: { studio: record.sourceStudioCommit, game: record.sourceGameCommit },
      ports: record.ports,
      studioWorktree: record.studioWorktree,
      gameWorktree: record.gameWorktree,
    };
    try {
      const checked = await checkFeatureWorkspace({ base: canonicalBase, name: record.name });
      return {
        ...row,
        ok: checked.ok,
        dirty: { studio: checked.studio?.dirty, game: checked.game?.dirty },
        python: checked.python,
        divergence: checked.game?.divergence,
        ignored: checked.ignored,
        registrations: { studio: checked.studio?.registered, game: checked.game?.registered },
        registryLock: checked.registryLock,
      };
    } catch (error) {
      return { ...row, ok: false, error: error.message };
    }
  }));
}

export async function checkFeatureWorkspace({ base, name }) {
  const authority = loadWorkspaceAuthority(base, name);
  if (authority.removed) return { name: authority.name, state: "removed", removed: true, tombstone: authority.record };
  const gameWorktree = assertOwnedPaths(authority);
  const record = authority.record;
  const problems = [];
  if (!existsSync(authority.manifestPath)) problems.push("workspace manifest is missing");
  else {
    const manifest = readJson(authority.manifestPath, `workspace manifest ${authority.name}`);
    if (manifest.schema !== FEATURE_WORKSPACE_SCHEMA) problems.push("workspace manifest schema is invalid");
    if (manifest.operationId !== record.operationId) problems.push("manifest operation id differs from active record");
    if (JSON.stringify(manifest.ports) !== JSON.stringify(record.ports)) problems.push("manifest ports differ from the active lease");
  }
  const studioRegistered = registeredWorktree(record.sourceStudioRoot, authority.studioWorktree);
  const gameRegistered = registeredWorktree(record.sourceGameRoot, gameWorktree);
  if (!studioRegistered) problems.push("Studio worktree registration is missing");
  if (!gameRegistered) problems.push("game worktree registration is missing");
  const studio = inspectRepository(authority.studioWorktree);
  const game = inspectRepository(gameWorktree, { requireAttached: true });
  if (studio.commit !== record.sourceStudioCommit) problems.push("Studio commit differs from the recorded source commit");
  if (game.ref !== `refs/heads/${record.gameBranch}`) problems.push("game branch ownership differs from the active record");
  const engineRoot = join(authority.studioWorktree, "external/neotolis-engine");
  assertPhysicalDirectory(engineRoot, "engine worktree");
  const engine = inspectRepository(engineRoot);
  if (engine.commit !== record.ownership.engineGitlink) problems.push("engine commit differs from the recorded gitlink");
  try {
    validateCreatedWorkspace(authority.studioWorktree, record.gameId, record.taskId, { requireEligible: false });
  } catch (error) {
    problems.push(error.message);
  }
  let pythonContract = record.python;
  if (typeof pythonContract?.required !== "boolean") {
    const venvRoot = join(authority.studioWorktree, ".venv");
    let sourceConfigured = false;
    try { sourceConfigured = Boolean(sourcePythonBootstrap(record.sourceStudioRoot)); }
    catch { sourceConfigured = true; }
    pythonContract = { required: sourceConfigured || existsSync(join(venvRoot, "pyvenv.cfg")) };
  }
  const python = inspectWorkspacePython(pythonContract, authority.studioWorktree);
  if (python.required && python.state !== "ready") problems.push(python.error || "Python environment is invalid");
  let integrationTip = null;
  let divergence = null;
  try {
    integrationTip = git(record.sourceGameRoot, ["rev-parse", "--verify", record.integrationRef]);
    const [behind, ahead] = git(gameWorktree, ["rev-list", "--left-right", "--count", `${record.integrationRef}...HEAD`])
      .split(/\s+/)
      .map(Number);
    divergence = { integrationTip, behindIntegration: behind, aheadOfIntegration: ahead };
  } catch (error) {
    problems.push(`integration ref diagnostic failed: ${error.message}`);
  }
  return {
    name: authority.name,
    state: record.state,
    removed: false,
    ok: problems.length === 0,
    problems,
    ports: record.ports,
    portOccupied: {
      devapi: !(await portAvailable(record.ports.devapi)),
      web: !(await portAvailable(record.ports.web)),
    },
    studio: { commit: studio.commit, dirty: studio.dirty, registered: studioRegistered },
    game: {
      commit: game.commit,
      branch: record.gameBranch,
      dirty: game.dirty,
      registered: gameRegistered,
      aheadOfSource: Number(git(gameWorktree, ["rev-list", "--count", `${record.sourceGameCommit}..HEAD`])),
      divergence,
    },
    engine: { commit: engine.commit, dirty: engine.dirty },
    python,
    ignored: {
      studio: ignoredPaths(authority.studioWorktree).length,
      game: ignoredPaths(gameWorktree).length,
      engine: ignoredPaths(engineRoot).length,
    },
    registryLock: lockDiagnostics(authority.base),
  };
}

export async function prepareFeatureWorkspacePython({ base, name }) {
  const authority = loadWorkspaceAuthority(base, name);
  if (authority.removed) throw new Error(`workspace '${authority.name}' was removed`);
  assertOwnedPaths(authority);
  const releaseLock = await acquireRegistryLock(authority.base);
  try {
    const record = readJson(authority.paths.active, `active workspace ${authority.name}`);
    assertManifestMatchesRecord(authority, record);
    if (record.state !== "ready") throw new Error("Python can be prepared only for a ready workspace");
    const python = prepareWorkspacePython(record.sourceStudioRoot, authority.studioWorktree, { ownPackages: true });
    record.python = python;
    record.completedSteps = [...new Set([...(record.completedSteps || []), "python-prepared"])];
    const manifest = readJson(authority.manifestPath, `workspace manifest ${authority.name}`);
    manifest.python = python;
    manifest.completedSteps = record.completedSteps;
    atomicWriteJson(authority.paths.active, record);
    atomicWriteJson(authority.manifestPath, manifest);
    return { name: authority.name, state: record.state, python };
  } finally {
    releaseLock();
  }
}

export async function reallocateWorkspacePorts({ base, name, devapiPort, webPort, failAt }) {
  const authority = loadWorkspaceAuthority(base, name);
  if (authority.removed) throw new Error(`workspace '${authority.name}' was removed`);
  assertOwnedPaths(authority);
  const releaseLock = await acquireRegistryLock(authority.base);
  try {
    const record = readJson(authority.paths.active, `active workspace ${authority.name}`);
    assertManifestMatchesRecord(authority, record);
    if (record.state !== "ready") throw new Error("ports can be changed only for a ready workspace");
    const excluded = new Set([record.ports.devapi, record.ports.web]);
    let nextDevapi = await allocatePort(authority.base, devapiPort, [17900, 17999], "devapi");
    if (excluded.has(nextDevapi) && devapiPort === undefined) {
      nextDevapi = await allocatePort(authority.base, nextDevapi + 1, [17900, 17999], "devapi");
    }
    let nextWeb = await allocatePort(authority.base, webPort, [5190, 5290], "web");
    if (excluded.has(nextWeb) && webPort === undefined) {
      nextWeb = await allocatePort(authority.base, nextWeb + 1, [5190, 5290], "web");
    }
    record.ports = { devapi: nextDevapi, web: nextWeb };
    if (record.ports.devapi === record.ports.web) throw new Error("DevAPI and web ports must be different");
    record.portsRevision = randomUUID();
    const manifest = readJson(authority.manifestPath, `workspace manifest ${authority.name}`);
    manifest.ports = record.ports;
    atomicWriteJson(authority.paths.active, record);
    if (failAt === "after-active-port-lease") throw new Error("injected failure after active port lease");
    manifest.portsRevision = record.portsRevision;
    atomicWriteJson(authority.manifestPath, manifest);
    return { name: authority.name, state: record.state, ports: record.ports };
  } finally {
    releaseLock();
  }
}

function deinitializeEngine(studioWorktree) {
  const enginePath = join(studioWorktree, "external/neotolis-engine");
  if (!existsSync(enginePath)) return;
  if (!existsSync(join(enginePath, ".git"))) {
    rmdirSync(enginePath);
    return;
  }
  const worktreeGitDir = resolve(studioWorktree, git(studioWorktree, ["rev-parse", "--git-dir"]));
  const commonGitDir = resolve(studioWorktree, git(studioWorktree, ["rev-parse", "--git-common-dir"]));
  const adminRelative = relative(commonGitDir, worktreeGitDir);
  if (!adminRelative.startsWith(`worktrees${sep}`)) {
    throw new Error("Studio linked-worktree Git administration path is not owned by this workspace");
  }
  git(studioWorktree, ["submodule", "deinit", "-f", "--", "external/neotolis-engine"]);
  if (existsSync(enginePath)) rmdirSync(enginePath);
  const modulesDir = join(worktreeGitDir, "modules");
  if (existsSync(modulesDir)) rmSync(modulesDir, { recursive: true, force: true });
}

// Admin directories of this workspace's own vanished worktrees; a repository-wide prune would also drop unrelated
// worktrees that are only temporarily unreachable.
function staleWorktreeAdminDirs(repo, worktreePaths) {
  const adminRoot = join(commonGitDir(repo), "worktrees");
  if (!existsSync(adminRoot)) return [];
  const wanted = new Set(worktreePaths
    .filter((path) => !lstatSync(join(path, ".git"), { throwIfNoEntry: false }))
    .map(comparablePath));
  return readdirSync(adminRoot)
    .map((entry) => join(adminRoot, entry))
    .filter((dir) => existsSync(join(dir, "gitdir")) && !existsSync(join(dir, "locked")))
    .filter((dir) => wanted.has(comparablePath(dirname(resolve(dir, readFileSync(join(dir, "gitdir"), "utf8").trim())))));
}

function assertAdminEngineCommitsKept(record, adminDir) {
  const engineGitDir = join(adminDir, "modules", "external", "neotolis-engine");
  if (!existsSync(engineGitDir)) return;
  // Its core.worktree names the vanished checkout; read-only commands get a work tree that exists.
  const gitDirArgs = ["--git-dir", engineGitDir, "--work-tree", engineGitDir];
  const head = git(engineGitDir, [...gitDirArgs, "rev-parse", "--verify", "HEAD"]);
  assertEngineCommitsKept(record, engineGitDir, head, gitDirArgs);
}

function removeWorktreeAdminDir(repo, adminDir) {
  assertPhysicalDirectory(adminDir, "worktree administration directory");
  if (!physicallyWithin(join(commonGitDir(repo), "worktrees"), adminDir)) {
    throw new Error(`worktree administration directory resolves outside its repository: ${adminDir}`);
  }
  rmSync(adminDir, { recursive: true, force: true });
}

function newestFileTime(path) {
  const stat = lstatSync(path);
  if (!stat.isDirectory()) return stat.mtimeMs;
  return readdirSync(path).reduce((newest, entry) => Math.max(newest, newestFileTime(join(path, entry))), 0);
}

// Only a removal transaction calls this: its safety check passed when removal started, so a worktree that Git began
// deleting (its .git link gone, files left behind) is finished unless something was written there since.
function finishInterruptedWorktreeRemoval(path, sourceRepo, authority, record) {
  if (!existsSync(path) || lstatSync(join(path, ".git"), { throwIfNoEntry: false })) return false;
  assertPhysicalDirectory(path, "interrupted worktree");
  if (comparablePath(realpathSync.native(path)) !== comparablePath(path) || !physicallyWithin(authority.root, path)) {
    throw new Error(`interrupted worktree path contains a link or reparse point: ${path}`);
  }
  const startedAt = Date.parse(record.removalStartedAt || "");
  if (!Number.isFinite(startedAt)) {
    record.removalStartedAt = new Date().toISOString();
    atomicWriteJson(authority.paths.active, record);
    throw new Error(`interrupted removal had no start time; inspect ${path}, then run recover again`);
  }
  assertNoLinksRecursively(path);
  if (newestFileTime(path) > startedAt) throw new Error(`files in ${path} changed after removal started; removal refused`);
  rmSync(path, { recursive: true, force: true });
  for (const adminDir of staleWorktreeAdminDirs(sourceRepo, [path])) removeWorktreeAdminDir(sourceRepo, adminDir);
  return true;
}

function removeWorktree(sourceRepo, path, args, authority, record) {
  try {
    git(sourceRepo, ["worktree", "remove", ...args, path]);
  } catch (error) {
    if (!finishInterruptedWorktreeRemoval(path, sourceRepo, authority, record)) throw error;
  }
}

async function continueRemoval(authority, record, { failAt } = {}) {
  const gameWorktree = join(authority.studioWorktree, "games", "private", record.gameId);
  assertOwnedPaths({ ...authority, record }, { allowMissing: true });
  finishInterruptedWorktreeRemoval(gameWorktree, record.sourceGameRoot, authority, record);
  if (!existsSync(gameWorktree)) finishInterruptedWorktreeRemoval(authority.studioWorktree, record.sourceStudioRoot, authority, record);
  const safety = assertRemovalSafety(authority, record);
  cleanOwnedIgnored(authority, record, safety);
  if (existsSync(gameWorktree)) {
    removeWorktree(record.sourceGameRoot, gameWorktree, [], authority, record);
    record.completedSteps = [...new Set([...(record.completedSteps || []), "game-worktree-removed"])];
    atomicWriteJson(authority.paths.active, record);
  }
  if (existsSync(authority.studioWorktree)) {
    deinitializeEngine(authority.studioWorktree);
    record.completedSteps = [...new Set([...(record.completedSteps || []), "engine-deinitialized"])];
    atomicWriteJson(authority.paths.active, record);
    removeWorktree(record.sourceStudioRoot, authority.studioWorktree, ["--force"], authority, record);
    record.completedSteps = [...new Set([...(record.completedSteps || []), "studio-worktree-removed"])];
    atomicWriteJson(authority.paths.active, record);
  }
  if (existsSync(authority.manifestPath)) rmSync(authority.manifestPath);
  if (existsSync(authority.root)) rmdirSync(authority.root);
  record.portsReleased = true;
  record.state = "removed";
  record.removedAt = new Date().toISOString();
  atomicWriteJson(authority.paths.active, record);
  if (failAt === "before-tombstone-rename") throw new Error("injected failure before tombstone rename");
  renameSync(authority.paths.active, authority.paths.tombstone);
  record.schema = "ai_studio.feature_workspace_tombstone.v1";
  atomicWriteJson(authority.paths.tombstone, record);
  return record;
}

export async function removeFeatureWorkspace({ base, name, failAt }) {
  const authority = loadWorkspaceAuthority(base, name);
  if (authority.removed) return authority.record;
  const gameWorktree = assertOwnedPaths(authority);
  const releaseLock = await acquireRegistryLock(authority.base);
  try {
    const record = readJson(authority.paths.active, `active workspace ${authority.name}`);
    assertManifestMatchesRecord(authority, record);
    if (record.state === "removing") return continueRemoval(authority, record, { failAt });
    if (record.state !== "ready") throw new Error(`workspace is ${record.state}; run recover`);
    assertRemovalSafety(authority, record);
    planOwnedIgnored(authority, record, { gameWorktree, engineRoot: join(authority.studioWorktree, "external/neotolis-engine") });
    if (!(await portsBecomeFree([record.ports.devapi, record.ports.web]))) {
      throw new Error("workspace ports are occupied; stop its processes before removal");
    }
    record.unmergedBranch = !branchMerged(record.sourceGameRoot, record.gameBranch, record.integrationRef);
    record.state = "removing";
    record.transactionMode = "remove";
    record.removalStartedAt = new Date().toISOString();
    atomicWriteJson(authority.paths.active, record);
    if (existsSync(authority.manifestPath)) {
      const manifest = readJson(authority.manifestPath, `workspace manifest ${authority.name}`);
      manifest.state = "removing";
      manifest.transactionMode = "remove";
      atomicWriteJson(authority.manifestPath, manifest);
    }
    return await continueRemoval(authority, record, { failAt });
  } catch (error) {
    if (existsSync(authority.paths.active)) {
      const record = readJson(authority.paths.active, `active workspace ${authority.name}`);
      if (record.state === "removing") {
        record.state = "recovery-required";
        record.transactionMode = "remove";
        record.recoveryErrors = [error.message];
        atomicWriteJson(authority.paths.active, record);
      }
    }
    throw error;
  } finally {
    releaseLock();
  }
}

export async function recoverFeatureWorkspace({ base, name }) {
  const authority = loadWorkspaceAuthority(base, name);
  if (authority.removed) return authority.record;
  const releaseLock = await acquireRegistryLock(authority.base, { allowStale: true });
  try {
    const record = readJson(authority.paths.active, `active workspace ${authority.name}`);
    assertOwnedPaths({ ...authority, record }, { allowMissing: true });
    assertSourceIdentity(record);
    assertManifestMatchesRecord(authority, record);
    const mode = record.transactionMode || (record.state === "creating" ? "create" : null);
    if (mode === "remove") return await continueRemoval(authority, record);
    if (mode === "create") {
      const safety = assertRemovalSafety({ ...authority, record }, record);
      cleanOwnedIgnored(authority, record, safety);
      const manifest = { ...record, schema: FEATURE_WORKSPACE_SCHEMA };
      const errors = rollbackCreate(manifest, authority.manifestPath, authority.paths.active);
      if (errors.length) throw new Error(`creation recovery incomplete: ${errors.join("; ")}`);
      return { name: authority.name, state: "rolled-back" };
    }
    throw new Error(`workspace '${authority.name}' does not need recovery`);
  } finally {
    releaseLock();
  }
}

export async function removeMergedFeatureWorkspaces({ base, apply = false }) {
  const canonicalBase = canonicalPhysicalPath(base, "workspace base");
  const rows = liveRecords(canonicalBase).map((record) => {
    const row = { name: record.name, state: record.state, gameId: record.gameId, gameBranch: record.gameBranch, eligible: false };
    try {
      if (record.state !== "ready") throw new Error(`workspace is ${record.state}`);
      const authority = loadWorkspaceAuthority(canonicalBase, record.name);
      if (!existsSync(authority.root)) throw new Error("workspace folder is missing; run forget-missing");
      row.integrationRef = record.integrationRef;
      row.merged = branchMerged(record.sourceGameRoot, record.gameBranch, record.integrationRef);
      if (!row.merged) throw new Error(`branch is not merged into ${record.integrationRef}`);
      const safety = assertRemovalSafety(authority, authority.record);
      planOwnedIgnored(authority, authority.record, safety);
      row.eligible = true;
    } catch (error) {
      row.reason = error.message;
    }
    return row;
  });
  if (apply) {
    for (const row of rows.filter((candidate) => candidate.eligible)) {
      try {
        row.state = (await removeFeatureWorkspace({ base: canonicalBase, name: row.name })).state;
        row.removed = true;
      } catch (error) {
        row.removed = false;
        row.error = error.message;
      }
    }
  }
  return { apply, workspaces: rows };
}

function staleWorkspaceAdminDirs(record, derived) {
  const found = [];
  for (const [root, owner, worktree] of [
    [record.sourceStudioRoot, record.ownership?.studioCommonGitDir, derived.studioWorktree],
    [record.sourceGameRoot, record.ownership?.gameCommonGitDir, join(derived.studioWorktree, "games", "private", record.gameId)],
  ]) {
    if (!root || !existsSync(root)) continue;
    assertPhysicalDirectory(root, "source repository");
    if (comparablePath(commonGitDir(root)) !== comparablePath(owner)) {
      throw new Error(`${root}: common Git directory does not match workspace ownership`);
    }
    for (const adminDir of staleWorktreeAdminDirs(root, [worktree])) found.push({ repo: root, adminDir });
  }
  return found;
}

export async function forgetMissingFeatureWorkspaces({ base, apply = false }) {
  const canonicalBase = canonicalPhysicalPath(base, "workspace base");
  const releaseLock = apply ? await acquireRegistryLock(canonicalBase) : () => {};
  try {
    const workspaces = [];
    for (const record of liveRecords(canonicalBase)) {
      const derived = derivedWorkspace(canonicalBase, record.name);
      if (existsSync(derived.root)) continue;
      const row = { name: record.name, state: record.state, gameId: record.gameId, gameBranch: record.gameBranch, worktreeRecords: [] };
      workspaces.push(row);
      let adminDirs;
      try {
        adminDirs = staleWorkspaceAdminDirs(record, derived);
        // The Studio admin directory still holds the workspace engine clone; its commits must survive elsewhere first.
        for (const { adminDir } of adminDirs) assertAdminEngineCommitsKept(record, adminDir);
        row.worktreeRecords = adminDirs.map(({ adminDir }) => adminDir);
      } catch (error) {
        row.skipped = error.message;
        continue;
      }
      if (!apply) continue;
      for (const { repo, adminDir } of adminDirs) removeWorktreeAdminDir(repo, adminDir);
      atomicWriteJson(derived.paths.tombstone, {
        ...record,
        schema: "ai_studio.feature_workspace_tombstone.v1",
        state: "removed",
        forgottenFromState: record.state,
        portsReleased: true,
        removedAt: new Date().toISOString(),
        forgotten: true,
      });
      rmSync(derived.paths.active);
      row.forgotten = true;
    }
    return { apply, workspaces };
  } finally {
    releaseLock();
  }
}

function printHuman(command, result) {
  if (command === "remove-merged") {
    for (const row of result.workspaces) {
      const outcome = !row.eligible
        ? `kept: ${row.reason}`
        : !result.apply ? `would remove (${row.merged})` : row.removed ? "removed" : `failed: ${row.error}`;
      console.log(`${row.name}\t${row.gameBranch}\t${outcome}`);
    }
    if (!result.apply) console.log("Dry run; pass --apply to remove the eligible workspaces.");
    return;
  }
  if (command === "forget-missing") {
    for (const row of result.workspaces) {
      const outcome = row.skipped ? `kept: ${row.skipped}` : result.apply ? "forgotten" : "would forget";
      console.log(`${row.name}\t${row.state}\t${outcome}; ${row.worktreeRecords.length} stale worktree records`);
    }
    if (!result.workspaces.length) console.log("No registry entries without a workspace folder.");
    if (!result.apply) console.log("Dry run; pass --apply to tombstone these entries and delete their stale worktree records.");
    return;
  }
  if (command === "list") {
    if (!result.length) {
      console.log("No active feature workspaces.");
      return;
    }
    for (const row of result) console.log(`${row.name}\t${row.state}\t${row.gameId}:${row.taskId ?? "no-task"}\t${row.gameBranch}`);
    return;
  }
  if (command === "check") {
    if (result.removed) console.log(`${result.name}: removed`);
    else console.log(`${result.name}: ${result.ok ? "OK" : `FAILED (${result.problems.join("; ")})`}`);
    return;
  }
  if (command === "new") {
    console.log(`Workspace ready: ${result.studioWorktree}`);
    console.log(result.taskId ? `Task: ${result.gameId}:${result.taskId}` : `Task: none (exploration workspace for ${result.gameId})`);
    console.log(`Game branch: ${result.gameBranch}`);
    console.log(`Studio commit: ${result.sourceStudioCommit}`);
    console.log(`Game commit: ${result.sourceGameCommit}`);
    console.log(`DevAPI: ${result.ports.devapi}; web: ${result.ports.web}`);
    for (const [repo, dirty] of Object.entries(result.sourceDirty)) {
      if (dirtyCount(dirty)) console.log(`Warning: omitted dirty ${repo} state: ${JSON.stringify(dirty)}`);
    }
    console.log(`Run the agent from: ${result.gameWorktree}`);
    console.log(`Game launch: <game.exe> --devapi ${result.ports.devapi} --fresh-state`);
    const ownServer = hasCopiedGameTooling(result.gameWorktree);
    const server = ownServer ? "tools/serve_web.mjs" : relative(result.gameWorktree, join(result.studioWorktree, "ai_studio", "game_tools", "serve_web.mjs")).replaceAll("\\", "/");
    console.log(`Web launch: node ${server} --port ${result.ports.web} --dir <dir>`);
    return;
  }
  if (command === "reallocate-ports") {
    console.log(`${result.name}: DevAPI ${result.ports.devapi}; web ${result.ports.web}`);
    return;
  }
  if (command === "prepare-python") {
    console.log(`${result.name}: Python ${result.python.state}`);
    return;
  }
  console.log(`${result.name}: ${result.state}`);
  if (result.unmergedBranch) console.log(`Warning: branch ${result.gameBranch} is not merged and was preserved.`);
}

export async function main(argv = process.argv.slice(2)) {
  const parsed = parseCommandLine(argv);
  const root = resolve(parsed.options.root || process.cwd());
  const base = resolve(parsed.options.base || defaultWorkspaceBase(root));
  let result;
  if (parsed.command === "new") result = await createFeatureWorkspace({ ...parsed.options, root, base });
  else if (parsed.command === "list") result = await listFeatureWorkspaces({ base });
  else if (parsed.command === "check") result = await checkFeatureWorkspace({ base, name: parsed.options.name });
  else if (parsed.command === "prepare-python") result = await prepareFeatureWorkspacePython({ base, name: parsed.options.name });
  else if (parsed.command === "recover") result = await recoverFeatureWorkspace({ base, name: parsed.options.name });
  else if (parsed.command === "reallocate-ports") result = await reallocateWorkspacePorts({ ...parsed.options, base });
  else if (parsed.command === "remove-merged") result = await removeMergedFeatureWorkspaces({ base, apply: parsed.options.apply === true });
  else if (parsed.command === "forget-missing") result = await forgetMissingFeatureWorkspaces({ base, apply: parsed.options.apply === true });
  else result = await removeFeatureWorkspace({ base, name: parsed.options.name });
  if (parsed.options.json) console.log(JSON.stringify(result, null, 2));
  else printHuman(parsed.command, result);
  if (parsed.command === "check" && result.ok === false) process.exitCode = 1;
  if (parsed.command === "remove-merged" && result.workspaces.some((row) => row.removed === false)) process.exitCode = 1;
  return result;
}

if (import.meta.url === pathToFileURL(process.argv[1] || "").href) {
  try {
    await main();
  } catch (error) {
    if (process.argv.includes("--json")) console.error(JSON.stringify({ ok: false, error: error.message }));
    else console.error(`error: ${error.message}`);
    process.exitCode = 1;
  }
}
