import { createHash } from "node:crypto";
import { closeSync, existsSync, lstatSync, mkdirSync, mkdtempSync, openSync, readFileSync, readdirSync, rmSync, statSync, writeFileSync } from "node:fs";
import { availableParallelism, tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { spawn, spawnSync } from "node:child_process";

import { main as buildWeb } from "./build_web.mjs";
import {
  packageWebArtifact,
  validateDependencies,
  validateWebArtifact,
  verifyDependencySources,
} from "./package_web.mjs";
import { holdTunnel } from "./tunnel.mjs";
import { smokePackagedWebArtifact } from "./package_web_smoke.mjs";
import { memorySummary, readMemoryBudget } from "./web_memory_budget.mjs";
import { checkShaderPaths } from "../shaders/check_shaders.mjs";
import { assertReleaseBuild, assertReleaseSources } from "./release_opt_flags.mjs";
import { createRuntimeBuildRecord } from "./lib/runtime_build.mjs";
import { assertHeadersTracked } from "./lib/generated_headers.mjs";
import { configureNative, missingHookArgs } from "./lib/native_configure.mjs";
import { findStudioRoot } from "./lib/studio_root.mjs";
import { dropForeignTree, usePinnedToolchain } from "./lib/toolchain.mjs";
import { readPackInputReceipt, usesPackInputReceipt } from "./lib/game_release_input_receipt.mjs";

// One CLI for every game. A game keeps a thin tools/game.mjs that passes its
// directory and, when it needs them, its own extra commands.
const TOOLS_DIR = dirname(fileURLToPath(import.meta.url));
const TARGET_CONFIG = await import(pathToFileURL(join(
  TOOLS_DIR, "..", "..", "features", "platform-sdk", "publish-targets", "target_config.mjs",
)).href);
const PACKAGE_TARGETS = new Set(TARGET_CONFIG.portalTargetNames());
const BUILD_TARGETS = new Set(TARGET_CONFIG.targetNames());
const COMMANDS = new Set(["doctor", "native", "build", "run", "tunnel", "test", "playable", "package", "portal-check", "verify", "clean"]);
// The tier vocabulary is shared with cmake/GameTests.cmake; CTest labels carry it.
export const TEST_TIERS = ["core", "slow", "taste"];
export const TEST_TIER_DEFAULT = "core";
const USAGE = `usage: node tools/game.mjs <doctor|native|scenario|build|run|tunnel|test|playable|package|portal-check|verify|clean> [native: --devapi] [native|test: --release] [--target ${TARGET_CONFIG.targetNames().join("|")}] [--assert-text] [--no-build] [--out <dir>] [--template-proof] [--skip-tests] [test: --tier core|slow|taste | --all | --only <test>] [--update-goldens] [test|verify: --verbose] [clean: --all]`;

function readJson(path, label) {
  let value;
  try { value = JSON.parse(readFileSync(path, "utf8").replace(/^\uFEFF/, "")); }
  catch (error) { throw new Error(`${label} is not valid JSON: ${error.message}`); }
  if (!value || typeof value !== "object" || Array.isArray(value)) throw new Error(`${label} must be an object`);
  return value;
}

// tiers: the game's own CTest tiers beyond the shared ones.
export function parseGameArgs(argv, { tiers = [] } = {}) {
  const command = argv[0] || "";
  if (!COMMANDS.has(command)) throw new Error(USAGE);
  const args = {
    command,
    target: ["playable", "package", "verify"].includes(command) ? "itch" : "local",
    targetSpecified: false,
    build: true,
    assertText: false,
    templateProof: false,
    skipTests: false,
    outDir: "",
    only: [],
    tier: "",
    all: false,
    updateGoldens: false,
    verbose: false,
    devapi: false,
    release: false,
  };
  for (let index = 1; index < argv.length; index += 1) {
    const arg = argv[index];
    if (arg === "--target") { args.target = argv[++index] || ""; args.targetSpecified = true; }
    else if (arg === "--assert-text") args.assertText = true;
    else if (arg === "--no-build") args.build = false;
    else if (arg === "--template-proof") args.templateProof = true;
    else if (arg === "--skip-tests") args.skipTests = true;
    else if (arg === "--out") args.outDir = argv[++index] || "";
    else if (arg === "--only") args.only.push(argv[++index] || "");
    else if (arg === "--tier") args.tier = argv[++index] || "";
    else if (arg === "--all") args.all = true;
    else if (arg === "--update-goldens") args.updateGoldens = true;
    else if (arg === "--verbose") args.verbose = true;
    else if (arg === "--devapi") args.devapi = true;
    else if (arg === "--release") args.release = true;
    else throw new Error(`unknown option: ${arg}\n${USAGE}`);
  }
  if (args.only.some((name) => !/^[A-Za-z0-9_.-]+$/.test(name))) throw new Error(`--only takes CTest names\n${USAGE}`);
  if ((args.only.length > 0 || args.updateGoldens || args.tier) && command !== "test") {
    throw new Error(`--only, --tier and --update-goldens are valid only for test\n${USAGE}`);
  }
  if (args.devapi && command !== "native") throw new Error(`--devapi is valid only for native\n${USAGE}`);
  if (args.release && !["native", "test"].includes(command)) throw new Error(`--release is valid only for native and test\n${USAGE}`);
  if (args.all && !["test", "clean"].includes(command)) throw new Error(`--all is valid only for test and clean\n${USAGE}`);
  if (args.tier && !TEST_TIERS.includes(args.tier) && !tiers.includes(args.tier)) throw new Error(`unknown test tier: ${args.tier}\n${USAGE}`);
  if ((args.tier ? 1 : 0) + (args.all ? 1 : 0) + (args.only.length > 0 ? 1 : 0) > 1) {
    throw new Error(`--tier, --all and --only cannot be combined\n${USAGE}`);
  }
  if (!BUILD_TARGETS.has(args.target) || (["package", "verify"].includes(command) && !PACKAGE_TARGETS.has(args.target))) {
    throw new Error(`unknown target for ${command}: ${args.target}`);
  }
  if (command === "portal-check" && !args.targetSpecified) throw new Error("portal-check requires --target <portal>");
  if (command === "portal-check" && !PACKAGE_TARGETS.has(args.target)) throw new Error("portal-check requires a portal target");
  if (!args.build && !["playable", "package", "verify"].includes(command)) throw new Error(`--no-build is not valid for ${command}`);
  if (args.templateProof && !["doctor", "test", "package", "verify"].includes(command)) throw new Error(`--template-proof is not valid for ${command}`);
  if (args.skipTests && command !== "verify") throw new Error(`--skip-tests is not valid for ${command}`);
  if (args.skipTests && !args.templateProof) throw new Error("--skip-tests is valid only with --template-proof");
  if (args.outDir && !["package", "verify"].includes(command)) throw new Error(`--out is not valid for ${command}`);
  if (args.verbose && !["test", "verify"].includes(command)) throw new Error(`--verbose is not valid for ${command}`);
  if (args.assertText && !["build", "run", "tunnel", "playable", "package", "portal-check", "verify"].includes(command)) {
    throw new Error(`--assert-text is not valid for ${command}`);
  }
  delete args.targetSpecified;
  return args;
}

function requiredScaffold(gameDir, ciWorkflow = true) {
  return [
    "CMakeLists.txt",
    "tools/game.mjs",
    "tools/build_web.mjs",
    "tools/lib/studio_root.mjs",
    "release/README.md",
    ...(ciWorkflow ? [".github/workflows/game-verify.yml"] : []),
  ].map((path) => join(gameDir, ...path.split("/")));
}

function validateGameIdentity(value) {
  if (value.schema !== "ai_studio.game.v1" || !/^[a-z][a-z0-9-]*$/.test(value.id || "")
      || !String(value.title || "").trim() || !/^[a-z][a-z0-9-]*$/.test(value.storageNamespace || "")) {
    throw new Error("game identity is invalid");
  }
  return value;
}

function validateTemplateIdentity(value) {
  if (JSON.stringify(Object.keys(value).sort()) !== JSON.stringify(["id", "schema", "storageNamespace", "title"])) {
    throw new Error("template identity has unexpected fields");
  }
  if (value.schema !== "ai_studio.template.v1" || !/^[a-z][a-z0-9-]*$/.test(value.id || "")
      || !String(value.title || "").trim() || !/^[a-z][a-z0-9-]*$/.test(value.storageNamespace || "")) {
    throw new Error("template identity is invalid");
  }
  return value;
}

// ciWorkflow: false for a game that keeps verification local and ships no CI.
export function doctorGame({ gameDir, templateProof = false, ciWorkflow = true } = {}) {
  const root = resolve(gameDir);
  const missing = requiredScaffold(root, ciWorkflow).filter((path) => !existsSync(path));
  if (missing.length) throw new Error(`game scaffold is missing: ${missing.map((path) => path.slice(root.length + 1)).join(", ")}`);
  if (templateProof) {
    const template = validateTemplateIdentity(readJson(join(root, "template.json"), "template identity"));
    const seed = readJson(join(root, "game-dependencies.json"), "template dependency seed");
    if (template.schema !== "ai_studio.template.v1" || seed.schema !== "ai_studio.game.dependencies.seed.v3") throw new Error("reference-template proof metadata is invalid");
    return { gameId: template.id, kind: "reference-template" };
  }
  const identity = validateGameIdentity(readJson(join(root, "game.json"), "game identity"));
  validateDependencies(readJson(join(root, "dependencies.json"), "dependencies"));
  return { gameId: identity.id, kind: "game" };
}

// With a capture, a step's output goes to the capture instead of the terminal:
// a green test run is read back by agents on every later turn, so it must stay
// one line, while a red one still shows what failed.
function run(command, args, cwd, label, env = process.env, capture = null) {
  if (!capture) {
    const result = spawnSync(command, args, { cwd, shell: false, stdio: "inherit", env });
    if (result.error) throw result.error;
    if (result.status !== 0) throw new Error(`${label} exited ${result.status ?? 1}`);
    return;
  }
  const result = spawnSync(command, args, {
    cwd, shell: false, env, encoding: "utf8", stdio: ["ignore", "pipe", "pipe"], maxBuffer: 512 * 1024 * 1024,
  });
  if (result.error) throw result.error;
  const output = `${result.stdout || ""}${result.stderr || ""}`;
  capture.steps.push({ label, command: [command, ...args].join(" "), output });
  if (result.status !== 0) {
    const error = new Error(`${label} exited ${result.status ?? 1}`);
    error.output = output;
    throw error;
  }
}

// Runs beside the native build and CTest, which never touch what it reads. Its
// output goes to a file, not a pipe: the native steps block this process's event
// loop, and a pipe nobody drains stalls the child once it fills.
function runNodeTests(gameDir, capture = null) {
  const tools = join(gameDir, "tools");
  const files = readdirSync(tools).filter((name) => name.endsWith(".test.mjs")).sort().map((name) => join("tools", name));
  // A game whose tools are all native has no Node tests; CTest is its whole suite.
  if (files.length === 0) return Promise.resolve();
  // Concurrency mirrors the studio gate; every heavy fixture is mkdtemp-isolated.
  const args = ["--test", `--test-timeout=${TEST_TIMEOUT_SECONDS * 1000}`, "--test-concurrency=4", ...files];
  const logDir = mkdtempSync(join(tmpdir(), "game-node-tests-"));
  const logPath = join(logDir, "node-tests.log");
  const log = openSync(logPath, "w");
  const child = spawn(process.execPath, args, { cwd: gameDir, shell: false, stdio: ["ignore", log, log] });
  closeSync(log);
  return new Promise((resolveRun, rejectRun) => {
    child.on("error", rejectRun);
    child.on("close", (code) => {
      const output = readFileSync(logPath, "utf8");
      rmSync(logDir, { recursive: true, force: true });
      if (capture) capture.steps.push({ label: "game tests", command: [process.execPath, ...args].join(" "), output });
      else process.stdout.write(output);
      if (code === 0) return resolveRun();
      const error = new Error(`game tests exited ${code ?? 1}`);
      error.output = output;
      rejectRun(error);
    });
  });
}

export function summarizeTestCapture(capture) {
  const text = capture.steps.map((step) => step.output).join("\n");
  const nodePassed = [...text.matchAll(/^(?:ℹ|#) pass (\d+)$/gm)].reduce((sum, match) => sum + Number(match[1]), 0);
  const passed = [...text.matchAll(/\d+% tests passed(?:, (\d+) tests? failed)? out of (\d+)/g)].map((match) => Number(match[2]) - Number(match[1] || 0));
  return { nodePassed, nativePassed: passed[0] ?? 0, releasePassed: passed[1] ?? null };
}

// Advisory: CTest runs tests side by side, so the longest one sets how long the
// whole run takes. Names those worth splitting or speeding up.
const SLOW_TEST_SECONDS = 5;
export function slowestTests(capture) {
  const text = capture.steps.map((step) => step.output).join("\n");
  return [...text.matchAll(/ Test +#\d+: (\S+) [. ]*\**[A-Za-z][A-Za-z ]* +([\d.]+) sec/g)]
    .map(([, name, seconds]) => ({ name, seconds: Number(seconds) }))
    .filter((row) => row.seconds >= SLOW_TEST_SECONDS)
    .sort((a, b) => b.seconds - a.seconds)
    .filter((row, index, rows) => rows.findIndex((other) => other.name === row.name) === index).slice(0, 3);
}

function writeTestLog(gameDir, capture) {
  const path = join(gameDir, "build", "logs", "game-test.log");
  mkdirSync(dirname(path), { recursive: true });
  writeFileSync(path, capture.steps.map((step) => `$ ${step.command}\n${step.output}`).join("\n"));
  return path;
}

function outputTail(output, lines = 80) {
  return String(output || "").trimEnd().split(/\r?\n/).slice(-lines).join("\n");
}

// Build variants per portal and preset pile up; native-debug is the iteration
// tree every test run and capture reuses, so it survives unless --all.
export function cleanBuild(gameDir, { all = false, remove = (path) => rmSync(path, { recursive: true, force: true }) } = {}) {
  const buildDir = join(gameDir, "build");
  if (!existsSync(buildDir)) return [];
  const removed = [];
  for (const entry of readdirSync(buildDir, { withFileTypes: true })) {
    if (!all && entry.name === "native-debug") continue;
    const path = join(buildDir, entry.name);
    const bytes = treeBytes(path);
    remove(path);
    removed.push({ name: entry.name, bytes });
  }
  return removed;
}

function treeBytes(path) {
  let bytes = 0;
  const stack = [path];
  while (stack.length) {
    const current = stack.pop();
    let info;
    try { info = lstatSync(current); } catch { continue; }
    if (info.isDirectory()) for (const name of readdirSync(current)) stack.push(join(current, name));
    else bytes += info.size;
  }
  return bytes;
}

// Runs the game's Node and native suites; quiet unless verbose.
// The Node suite starts first and runs while the native build and CTest do; a
// native failure is reported ahead of a Node one.
// nativeReleaseTest repeats the native selection in the release build, for bugs
// that only full optimization shows.
export async function runTestSuites(gameDir, { nodeTest, nativeTest, nativeReleaseTest = null, selection, updateGoldens = false, includeNode = true, verbose = false }) {
  const capture = verbose ? null : { steps: [] };
  const started = Date.now();
  try {
    let nodeRun = null;
    if (includeNode) nodeRun = Promise.resolve(nodeTest(gameDir, capture));
    let nativeError = null;
    try {
      nativeTest(gameDir, { selection, updateGoldens, capture });
      nativeReleaseTest?.(gameDir, { selection, capture });
    } catch (error) { nativeError = error; }
    let nodeError = null;
    try { await nodeRun; } catch (error) { nodeError = error; }
    if (nativeError && nodeError) {
      nativeError.message = `${nativeError.message}; also ${nodeError.message}`;
      nativeError.output = [nodeError.output, nativeError.output].filter(Boolean).join("\n");
    }
    if (nativeError || nodeError) throw nativeError || nodeError;
  } catch (error) {
    if (capture) {
      const log = writeTestLog(gameDir, capture);
      error.message = `${error.message}\n${outputTail(error.output)}\nfull log: ${log}`;
    }
    throw error;
  }
  if (!capture) return "";
  const log = writeTestLog(gameDir, capture);
  const { nodePassed, nativePassed, releasePassed } = summarizeTestCapture(capture);
  const seconds = ((Date.now() - started) / 1000).toFixed(1);
  const slow = slowestTests(capture);
  return `node ${nodePassed} passed, native ${nativePassed} passed${releasePassed === null ? "" : `, native release ${releasePassed} passed`} in ${seconds}s; log: ${log}${slow.length ? `\nslowest: ${slow.map((row) => `${row.name} ${row.seconds.toFixed(0)}s`).join(", ")}` : ""}`;
}

// Advisory: known shader driver hazards are reported beside the test result and never fail it.
export function shaderWarnings(gameDir, check = checkShaderPaths) {
  let found;
  try { found = check([gameDir]).diagnostics; } catch { return ""; }  // a game without shaders
  if (!found.length) return "";
  return `\nwarning: ${found.length} shader finding(s); list: node ai_studio/shaders/check_shaders.mjs ${gameDir}`;
}

const isDirectory = (path) => statSync(path, { throwIfNoEntry: false })?.isDirectory() ?? false;

// CTest labels are the only record of which tier a test belongs to, so the
// runner reads them back instead of keeping a second list that drifts.
export function ctestCatalogue(buildDir, spawn = spawnSync) {
  const result = spawn("ctest", ["--test-dir", buildDir, "--show-only=json-v1"], {
    encoding: "utf8", shell: false, stdio: ["ignore", "pipe", "pipe"],
  });
  if (result.error) throw result.error;
  if (result.status !== 0) throw new Error(`CTest discovery exited ${result.status ?? 1}`);
  const buildRoot = `${buildDir.replace(/\\/g, "/").replace(/\/+$/, "").toLowerCase()}/`;
  const catalogue = JSON.parse(result.stdout).tests.map((entry) => {
    const property = (name) => [].concat((entry.properties || []).find((item) => item.name === name)?.value ?? []);
    const labels = property("LABELS");
    const argv = Array.isArray(entry.command) ? entry.command : [];
    // Every executable a test runs out of the build tree is a target it needs
    // built: its own, a tool it drives under another name, or the binary a Node
    // or Python contract is handed in argv or ENVIRONMENT. The interpreter itself
    // is not, and neither is a pack, data file or existing directory read out of
    // the tree (a binary dir exists from configure on; an executable may not yet).
    const environment = property("ENVIRONMENT").map(String).filter((pair) => pair.includes("="))
      .map((pair) => pair.slice(pair.indexOf("=") + 1));
    const targets = [...argv, ...environment]
      .map((arg) => String(arg).replace(/\\/g, "/"))
      .filter((arg) => arg.toLowerCase().startsWith(buildRoot) && !isDirectory(arg))
      .map((arg) => arg.split("/").pop() || "")
      .filter((name) => /\.exe$/i.test(name) || (name !== "" && !name.includes(".")))
      .map((name) => name.replace(/\.exe$/i, ""));
    // A checkout reached through a link can report an executable outside the
    // queried tree; a matching test name still identifies that target.
    const own = (String(argv[0] || "").replace(/\\/g, "/").split("/").pop() || "").replace(/\.exe$/i, "");
    if (own === entry.name) targets.push(entry.name);
    return {
      name: entry.name,
      tier: String(labels[0] || ""),
      // CTest omits unbuilt commands; the test name need not name a build target.
      targets: argv.length === 0 ? null : [...new Set(targets)],
    };
  });
  return catalogue;
}

// A test with no tier would belong to no tier and quietly stop running. The
// check lives after the build, where CMake has regenerated the labels.
export function assertTiersLabelled(catalogue) {
  const unlabelled = catalogue.filter((entry) => !entry.tier);
  if (unlabelled.length > 0) {
    throw new Error(`tests without a tier label: ${unlabelled.map((entry) => entry.name).join(", ")}`);
  }
  return catalogue;
}

// A tier selects tests; the targets those tests need are what gets built. The
// game target is always built so a failing test can be reproduced by playing.
// gameTarget: the game's playable CMake target, when it is not named "game".
export function selectTests(catalogue, selection = {}, { gameTarget = "game" } = {}) {
  const mode = selection.mode || "tier";
  const selected = mode === "all" ? catalogue
    : mode === "only" ? catalogue.filter((entry) => selection.names.includes(entry.name))
    : catalogue.filter((entry) => entry.tier === (selection.tier || TEST_TIER_DEFAULT));
  if (mode === "only") {
    const missing = selection.names.filter((name) => !catalogue.some((entry) => entry.name === name));
    if (missing.length > 0) throw new Error(`unknown test name: ${missing.join(", ")}`);
  }
  return {
    names: selected.map((entry) => entry.name),
    // Default targets cover unresolved executables without widening the test selection.
    targets: mode === "all" || selected.some((entry) => entry.targets === null)
      ? [] : [...new Set([gameTarget, ...selected.flatMap((entry) => entry.targets)])],
  };
}

// The generated game has no include(CTest), so a hung test would otherwise
// wait forever; a test's own TIMEOUT property still wins.
const TEST_TIMEOUT_SECONDS = 600;

export function ctestParallelism(environment = process.env) {
  const raw = environment.CTEST_PARALLEL_LEVEL;
  if (raw === undefined || raw === "") return availableParallelism();
  const jobs = Number(raw);
  if (!Number.isSafeInteger(jobs) || jobs < 0) throw new Error("CTEST_PARALLEL_LEVEL must be a non-negative integer");
  return jobs;
}

// Debug trees compile at -O1: asserts, debug code and symbols stay, and simulation
// tests run about twice as fast. GAME_DEBUG_O0=1 brings -O0 back for a debugger
// session. The flags are edited in the cache because their defaults differ per
// platform and existing trees keep the ones they were configured with.
export function debugOptimizationArgs(cache, env = process.env) {
  if (!/^CMAKE_BUILD_TYPE:\w+=Debug\r?$/m.test(cache)) return [];
  const level = env.GAME_DEBUG_O0 === "1" ? "-O0" : "-O1";
  return ["C", "CXX"].flatMap((language) => {
    const flags = cache.match(new RegExp(`^CMAKE_${language}_FLAGS_DEBUG:\\w+=(.*?)\\r?$`, "m"))?.[1];
    if (flags === undefined) return [];
    const wanted = `${flags.replace(/(^|\s)[-/]O\w*/g, "")} ${level}`.trim();
    return wanted === flags ? [] : [`-DCMAKE_${language}_FLAGS_DEBUG=${wanted}`];
  });
}

// The same flags on the first configure save a new tree the second one.
function freshDebugFlags(args, env = process.env) {
  if (process.platform !== "win32" || !args.includes("-DCMAKE_BUILD_TYPE=Debug")) return [];
  return debugOptimizationArgs("CMAKE_BUILD_TYPE:STRING=Debug\nCMAKE_C_FLAGS_DEBUG:STRING=\nCMAKE_CXX_FLAGS_DEBUG:STRING=\n", env);
}

function settleTreeFlags(buildDir, runCmake) {
  const cachePath = join(buildDir, "CMakeCache.txt");
  if (!existsSync(cachePath)) return;
  const cache = readFileSync(cachePath, "utf8");
  const args = [...debugOptimizationArgs(cache), ...missingHookArgs(cache)];
  if (args.length) runCmake([...args, buildDir]);
}

const nativeTestDir = (gameDir, release) => join(gameDir, "build", release ? "native-release-tests" : "native-debug");

export function nativeTestPlan(gameDir, platform = process.platform, configured = false, selection = {}) {
  const buildDir = nativeTestDir(gameDir, selection.release);
  const mode = selection.mode || "tier";
  const targets = selection.targets || [];
  return [
    ...(configured ? [] : [
      ["cmake", "-S", gameDir, "-B", buildDir, "-G", "Ninja", "-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++",
        `-DCMAKE_BUILD_TYPE=${selection.release ? "Release" : "Debug"}`,
        ...(platform === "linux" && !selection.release ? ["-DCMAKE_EXE_LINKER_FLAGS_DEBUG=-fsanitize=address,undefined"] : [])],
    ]),
    ["cmake", "--build", buildDir, ...(targets.length > 0 ? ["--target", ...targets] : [])],
    ["ctest", "--test-dir", buildDir, "--output-on-failure", "-j", String(ctestParallelism()),
      "--timeout", String(TEST_TIMEOUT_SECONDS),
      // A named tier or test that matches nothing is a typo or a lost label, not a pass.
      ...(mode === "all" ? []
        : mode === "only" ? ["--no-tests=error", "-R", `^(${selection.names.join("|")})$`]
        : ["--no-tests=error", "-L", `^${selection.tier || TEST_TIER_DEFAULT}$`]),
    ],
  ];
}

// Golden banks are addressed absolutely because CTest gives each test its own
// working directory; recording is opt-in so a normal run can never rewrite one.
export function goldenEnvironment(gameDir, updateGoldens, env = process.env) {
  const next = { ...env, GAME_GOLDENS_DIR: join(gameDir, "tests", "goldens") };
  if (updateGoldens) next.GAME_UPDATE_GOLDENS = "1";
  else delete next.GAME_UPDATE_GOLDENS;
  return next;
}

// dependencies.settle: a game that owns how its native-debug tree is configured
// gets it ready itself, through the runner it is handed; the tree is then configured.
export function runNativeTests(gameDir, options = {}, dependencies = {}) {
  const runCommand = dependencies.run || run;
  const catalogue = dependencies.catalogue || ctestCatalogue;
  const env = goldenEnvironment(gameDir, options.updateGoldens === true);
  mkdirSync(env.GAME_GOLDENS_DIR, { recursive: true });
  const cmake = (args, label) => runCommand("cmake", args, gameDir, label, env, options.capture);
  const configure = dependencies.run ? (args) => cmake(args, "native game tests")
    : (args) => configureNative({ gameDir, args: [...args, ...freshDebugFlags(args, env)], env, runCmake: (seeded) => cmake(seeded, "native game tests") });
  const selection = { ...options.selection };
  const buildDir = nativeTestDir(gameDir, selection.release);
  let configured = true;
  if (!dependencies.run) dropForeignTree(buildDir);
  if (dependencies.settle) {
    dependencies.settle((command, args, label) => runCommand(command, args, gameDir, label, env, options.capture), env);
  } else {
    configured = existsSync(join(buildDir, "CMakeCache.txt")) && existsSync(join(buildDir, "build.ninja"));
    // Ninja regenerates the build graph before discovery, so a new test is visible
    // without paying for a second configure process on every iteration.
    if (configured) settleTreeFlags(buildDir, (args) => cmake(args, "native test flags"));
    if (configured) cmake(["--build", buildDir, "--target", "build.ninja"], "native test graph refresh");
  }
  if (configured) Object.assign(selection, selectTests(catalogue(buildDir), selection, { gameTarget: dependencies.gameTarget }));
  for (const [command, ...args] of nativeTestPlan(gameDir, process.platform, configured, selection)) {
    if (command === "cmake" && args[0] === "-S") {
      configure(args);
      settleTreeFlags(buildDir, (flags) => cmake(flags, "native test flags"));
      continue;
    }
    runCommand(command, args, gameDir, "native game tests", env, options.capture);
    // CMake regenerates during the build step, so the labels are only settled
    // once it has run.
    if (command === "cmake" && args[0] === "--build") {
      assertTiersLabelled(catalogue(buildDir));
      if (!dependencies.run) assertHeadersTracked(buildDir);
    }
  }
}

// Has a tree of its own: a game may configure build/native-release for shipping.
// A game's own nativeTest configures a debug tree, so this run bypasses it.
export function runNativeReleaseTests(gameDir, options = {}) {
  return runNativeTests(gameDir, { ...options, updateGoldens: false, selection: { ...options.selection, release: true } });
}

// The PC build for everyday work. The plain debug tree is the one `test` uses, so
// a configured tree is only built: Ninja reconfigures it when its inputs change.
// gameTarget: the game's playable CMake target, when it is not named "game".
export function nativeBuildPlan(gameDir, { devapi = false, release = false, gameTarget = "game" } = {}, configured = false) {
  const variant = release ? (devapi ? "native-devapi-release" : "native-release") : devapi ? "devapi-debug" : "native-debug";
  const buildDir = join(gameDir, "build", variant);
  return {
    buildDir,
    exe: join(buildDir, "bin", process.platform === "win32" ? `${gameTarget}.exe` : gameTarget),
    steps: [
      ...(configured ? [] : [
        ["cmake", "-S", gameDir, "-B", buildDir, "-G", "Ninja", "-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++",
          `-DCMAKE_BUILD_TYPE=${release ? "Release" : "Debug"}`, ...(devapi ? ["-DGAME_DEVAPI_ENABLED=ON"] : [])],
      ]),
      ["cmake", "--build", buildDir, "--target", gameTarget],
    ],
  };
}

function buildNative(gameDir, options) {
  const { buildDir } = nativeBuildPlan(gameDir, options);
  dropForeignTree(buildDir);
  const configured = existsSync(join(buildDir, "CMakeCache.txt")) && existsSync(join(buildDir, "build.ninja"));
  for (const [command, ...args] of nativeBuildPlan(gameDir, options, configured).steps) {
    if (args[0] === "-S") configureNative({ gameDir, args: [...args, ...freshDebugFlags(args)], runCmake: (seeded) => run("cmake", seeded, gameDir, "native build") });
    else {
      settleTreeFlags(buildDir, (flags) => run("cmake", flags, gameDir, "native build flags"));
      run(command, args, gameDir, "native build");
    }
  }
  assertHeadersTracked(buildDir, options.gameTarget || "game");
}

const releasePreset = (assertText) => assertText ? "wasm-release-asserts" : "wasm-release";

function buildGame(gameDir, target, assertText = false) {
  const code = buildWeb(["--preset", releasePreset(assertText), "--target", target, "--no-debug-ui"], process.env, { gameDir });
  if (code !== 0) throw new Error(`web build exited ${code}`);
}

function artifactDir(gameDir, target, assertText = false) {
  const preset = releasePreset(assertText);
  return join(gameDir, "build", target === "local" ? preset : `${preset}-${target}`, "bin");
}

/* A game that calls a remote service records the endpoints CMake compiled in
   beside the build; the smoke admits only those, failed as if offline. No record
   means no remote endpoint. */
export function buildRemoteEndpoints(gameDir, target, { read = readFileSync, exists = existsSync, artifactDir: artifactDirFor = artifactDir } = {}) {
  const path = join(dirname(artifactDirFor(gameDir, target)), "remote_endpoints.json");
  if (!exists(path)) return [];
  let record;
  try { record = JSON.parse(read(path, "utf8")); }
  catch (error) { throw new Error(`remote endpoint record is unreadable (reconfigure the build): ${path}: ${error.message}`); }
  const urls = record?.allowedRemoteUrls;
  if (!Array.isArray(urls) || !urls.every((url) => typeof url === "string")) throw new Error(`remote endpoint record is malformed: ${path}`);
  return urls;
}

/* One verdict for a portal submission. The three checks belong to three owners
   -- the feature owns the artifact contract and the SDK probe, the studio owns
   the store spec -- and a release is only ready when all three agree, so they
   are asked together rather than remembered separately. */
// artifactDir names where a game with its own web layout keeps its artifact.
// gameArtifact { args(gameDir, target), replacesFeatureInspect? } adds the game's
// own artifact check after the feature's inspect; it may replace the inspect
// only by saying why, and the plan carries that as a note the run prints.
export function portalCheckPlan(studioRoot, gameDir, target, { exists = existsSync, artifactDir: artifactDirFor = artifactDir, gameArtifact = null, assertText = false } = {}) {
  if (!PACKAGE_TARGETS.has(target)) throw new Error("portal-check requires a portal target");
  const steps = [];
  const replaces = String(gameArtifact?.replacesFeatureInspect || "").trim();
  if (gameArtifact?.replacesFeatureInspect !== undefined && !replaces) throw new Error("a game artifact check that replaces the feature inspect must say why");
  if (!replaces) {
    steps.push({
      id: "artifact",
      args: [join(studioRoot, "features", "platform-sdk", "scripts", "artifact_tools.mjs"),
        "inspect", "--target", target, "--artifact", artifactDirFor(gameDir, target)],
    });
  }
  if (gameArtifact) {
    steps.push({
      id: replaces ? "artifact" : "game-artifact",
      args: gameArtifact.args(gameDir, target, assertText),
      ...(replaces ? { note: `the game's artifact check replaces features/platform-sdk artifact_tools inspect: ${replaces}` } : {}),
    });
  }

  const spec = join(studioRoot, "ai_studio", "store_kit", `${target}_spec.json`);
  const storeDir = join(gameDir, "release", "store", target);
  if (exists(spec)) {
    steps.push({
      id: "store",
      args: [join(studioRoot, "ai_studio", "store_kit", "check.mjs"),
        "--portal", target, "--dir", storeDir],
      skip: exists(storeDir) ? null : `no store draft at ${storeDir}`,
    });
  }

  /* Only Yandex ships a dev server a game can be driven inside. The other
     portals prove their SDK in a console nobody can reach from here, so the
     row is absent rather than silently passing. */
  const probe = join(studioRoot, "features", "platform-sdk", "scripts", `${target}_sdk_probe.mjs`);
  if (exists(probe)) {
    steps.push({
      id: "sdk",
      args: [probe, "--artifact", artifactDirFor(gameDir, target)],
      skip: exists(artifactDirFor(gameDir, target)) ? null : "no built artifact to drive",
    });
  }
  return steps;
}

function portalCheck(gameDir, target, layout = {}) {
  const studioRoot = findStudioRoot(gameDir);
  const rows = [];
  for (const step of portalCheckPlan(studioRoot, gameDir, target, layout)) {
    if (step.note) console.log(`NOTE  ${step.id}: ${step.note}`);
    if (step.skip) {
      rows.push({ id: step.id, ok: false, detail: step.skip });
      continue;
    }
    const result = spawnSync(process.execPath, step.args, { cwd: gameDir, encoding: "utf8", shell: false });
    const output = `${result.stdout || ""}${result.stderr || ""}`.trim();
    rows.push({ id: step.id, ok: result.status === 0, detail: output });
  }
  for (const row of rows) {
    console.log(`${row.ok ? "PASS" : "FAIL"}  ${row.id}`);
    if (row.detail) console.log(row.detail.split("\n").map((line) => `    ${line}`).join("\n"));
  }
  if (rows.some((row) => !row.ok)) throw new Error(`portal-check failed for ${target}`);
  return rows;
}

function gitRevision(cwd, label) {
  const safe = resolve(cwd).replaceAll("\\", "/");
  const result = spawnSync("git", ["-c", `safe.directory=${safe}`, "rev-parse", "HEAD"], { cwd, encoding: "utf8", shell: false });
  const revision = result.status === 0 ? result.stdout.trim().toLowerCase() : "";
  if (!/^[0-9a-f]{40}$/.test(revision)) throw new Error(`${label} requires an exact Git revision`);
  return revision;
}

function referenceTemplatePackageMetadata(gameDir) {
  const template = validateTemplateIdentity(readJson(join(gameDir, "template.json"), "template identity"));
  const seed = readJson(join(gameDir, "game-dependencies.json"), "template dependency seed");
  const studioRoot = findStudioRoot(gameDir);
  const repoRevision = gitRevision(studioRoot, "reference-template proof");
  const engineRevision = gitRevision(join(studioRoot, seed.engine?.source || ""), "reference-template engine proof");
  const dependencies = {
    schema: "ai_studio.game.dependencies.v3",
    engine: { ...seed.engine, version: engineRevision.slice(0, 8), revision: engineRevision },
    features: (seed.features || []).map((feature) => ({ ...feature })),
    compatibility: `${seed.compatibility}; reference-template proof at exact Studio revision ${repoRevision}`,
  };
  validateDependencies(dependencies);
  return {
    identity: {
      schema: "ai_studio.game.v1", id: template.id, title: template.title, storageNamespace: template.storageNamespace,
    },
    dependencies,
    proof: "reference-template",
    webReadinessAsset: dependencies.features.some(feature => feature.id === "startup-pack") ? "assets/game.ntpack" : undefined,
  };
}

function gamePackageMetadata(gameDir, templateProof) {
  if (templateProof) return referenceTemplatePackageMetadata(gameDir);
  const { webReadinessAsset } = readJson(join(gameDir, "game.json"), "game identity");
  return { dependencies: validateDependencies(readJson(join(gameDir, "dependencies.json"), "dependencies")), proof: "game", webReadinessAsset };
}

async function auditGameReleaseAssets({ gameDir, artifactDir: releaseArtifactDir, studioRoot, dependencies, target, assertText = false }) {
  const modulePath = join(studioRoot, "ai_studio", "assets", "manifests", "game_release.mjs");
  const { assertGameReleaseAssets } = await import(pathToFileURL(modulePath).href);
  const runtimeBuild = createRuntimeBuildRecord({
    gameDir, studioRoot, dependencies, compileProfile: TARGET_CONFIG.compileProfileForTarget(target, releasePreset(assertText)),
  });
  const receiptPaths = usesPackInputReceipt(gameDir)
    ? readPackInputReceipt({ gameDir, studioRoot, artifactDir: releaseArtifactDir, fingerprint: runtimeBuild.fingerprint }) : undefined;
  const result = assertGameReleaseAssets(gameDir, { receiptPaths });
  const assetPack = readFileSync(join(releaseArtifactDir, "assets", "game.ntpack"));
  return {
    schema: "ai_studio.game_release_asset_audit.v1",
    ok: true,
    packed: result.packed,
    runtimeFingerprint: runtimeBuild.fingerprint,
    assetPackSha256: createHash("sha256").update(assetPack).digest("hex"),
  };
}

export async function packageGame(options, dependencies = {}, metadata = null) {
  const gameDir = resolve(dependencies.gameDir);
  if (options.build) (dependencies.build || buildGame)(gameDir, options.target, options.assertText);
  const proof = metadata || gamePackageMetadata(gameDir, options.templateProof);
  const studioRoot = findStudioRoot(gameDir);
  const releaseArtifactDir = artifactDir(gameDir, options.target, options.assertText);
  const assetAuditProof = await (dependencies.assetAudit || auditGameReleaseAssets)({
    gameDir, artifactDir: releaseArtifactDir, studioRoot, dependencies: proof.dependencies, target: options.target, assertText: options.assertText,
  });
  const packaged = await packageWebArtifact({
    gameDir,
    artifactDir: releaseArtifactDir,
    target: options.target,
    studioRoot,
    assetAuditProof,
    compileProfile: TARGET_CONFIG.compileProfileForTarget(options.target, releasePreset(options.assertText)),
    ...(options.outDir ? { outDir: resolve(gameDir, options.outDir) } : {}),
    ...proof,
    ...(metadata ? { dependencyVerifier: () => {} } : {}),
  });
  return packaged;
}

// gates: test seams only. main() never passes them, so a game's shim cannot
// replace the release optimization gate through its dependencies.
export async function executeGameCommand(args, dependencies = {}, gates = {}) {
  if (!dependencies.gameDir) throw new Error("the game CLI needs the game directory");
  const gameDir = resolve(dependencies.gameDir);
  const releaseSources = gates.releaseSources || assertReleaseSources;
  const releaseBuild = gates.releaseBuild || assertReleaseBuild;
  const doctor = dependencies.doctor || doctorGame;
  const nodeTest = dependencies.nodeTest || runNodeTests;
  const nativeTest = dependencies.nativeTest || runNativeTests;
  const nativeReleaseTest = dependencies.nativeReleaseTest || runNativeReleaseTests;
  const loadMetadata = dependencies.loadMetadata || gamePackageMetadata;
  const verifyDependencies = dependencies.verifyDependencies || ((metadata, proofOptions) => verifyDependencySources({ studioRoot: findStudioRoot(gameDir), dependencies: metadata.dependencies, ...proofOptions }));
  const packageGameOwned = dependencies.package || ((options, metadata) => packageGame(
    options, { gameDir, assetAudit: dependencies.assetAudit }, metadata,
  ));
  const smokePackage = dependencies.smoke || smokePackagedWebArtifact;
  const remoteEndpoints = dependencies.remoteEndpoints || buildRemoteEndpoints;
  // A game whose web build has its own layout names its artifact directory and validator.
  const artifactDirFor = dependencies.artifactDir || artifactDir;
  const validateArtifact = dependencies.validateArtifact || validateWebArtifact;
  // The release tree is the parent of the artifact directory, whichever layout the game uses.
  const checkReleaseBuild = (target, assertText) => releaseBuild(dirname(artifactDirFor(gameDir, target, assertText)));
  const prepare = (templateProof = false, proofOptions = undefined) => {
    doctor({ gameDir, templateProof });
    releaseSources({ gameDir, studioRoot: resolve(TOOLS_DIR, "..", "..") });
    const metadata = loadMetadata(gameDir, templateProof);
    verifyDependencies(metadata, proofOptions);
    return metadata;
  };
  // A game may package its own way; the archive is removed when its build fails the gate.
  const packageReleased = async (options, metadata) => {
    const result = await packageGameOwned(options, metadata);
    try {
      checkReleaseBuild(options.target, options.assertText);
    } catch (error) {
      if (result?.zipPath) rmSync(resolve(gameDir, result.zipPath), { force: true });
      throw error;
    }
    return result;
  };
  if (args.command === "clean") {
    const removed = (dependencies.clean || cleanBuild)(gameDir, { all: args.all });
    const megabytes = (bytes) => (bytes / 1024 / 1024).toFixed(0);
    for (const row of removed) console.log(`removed ${megabytes(row.bytes).padStart(6)} MB  build/${row.name}`);
    const freed = removed.reduce((sum, row) => sum + row.bytes, 0);
    return { message: `clean freed ${megabytes(freed)} MB${args.all ? "" : "; kept build/native-debug"}` };
  }
  if (args.command === "doctor") {
    const result = doctor({ gameDir, templateProof: args.templateProof });
    verifyDependencies(loadMetadata(gameDir, args.templateProof));
    return { message: `doctor passed (${result.gameId})` };
  }
  if (args.command === "build") {
    prepare(false);
    (dependencies.build || buildGame)(gameDir, args.target, args.assertText);
    checkReleaseBuild(args.target, args.assertText);
    return { message: `built ${releasePreset(args.assertText)}-${args.target}` };
  }
  if (args.command === "native") {
    const options = { devapi: args.devapi, release: args.release, gameTarget: dependencies.gameTarget };
    const { buildDir, exe } = nativeBuildPlan(gameDir, options);
    (dependencies.nativeBuild || buildNative)(gameDir, options);
    if (args.release) releaseBuild(buildDir);
    return { message: `built ${exe}` };
  }
  if (args.command === "run") {
    run(process.execPath, [join(TOOLS_DIR, "serve_web.mjs"), "--preset", releasePreset(args.assertText), "--target", args.target], gameDir, "game server");
    return { message: "game server stopped" };
  }
  if (args.command === "tunnel") {
    const site = artifactDirFor(gameDir, args.target, args.assertText);
    if (!existsSync(join(site, "index.html"))) {
      const flags = `${args.target === "local" ? "" : ` --target ${args.target}`}${args.assertText ? " --assert-text" : ""}`;
      throw new Error(`no web build in ${site}; run: node tools/game.mjs build${flags}`);
    }
    await (dependencies.tunnel || holdTunnel)(site);
    return { message: "tunnel closed" };
  }
  if (args.command === "test") {
    // Iteration gate: dependency shape/version checks stay hard, but a dirty
    // engine/feature tree only warns here — release lanes still require clean.
    prepare(args.templateProof, { cleanliness: "warn" });
    const only = args.only || [];
    const selection = args.all ? { mode: "all" }
      : only.length > 0 ? { mode: "only", names: only }
      : { mode: "tier", tier: args.tier || TEST_TIER_DEFAULT };
    // The Node suite is core-tier logic: a focused or a wider-tier run leaves it out.
    const includeNode = selection.mode === "all" || (selection.mode === "tier" && selection.tier === TEST_TIER_DEFAULT);
    const summary = await runTestSuites(gameDir, {
      nodeTest, nativeTest: args.release ? nativeReleaseTest : nativeTest, selection, updateGoldens: args.updateGoldens, includeNode, verbose: args.verbose,
    });
    const verdict = args.updateGoldens ? "goldens recorded" : "game tests passed";
    const shaders = includeNode ? shaderWarnings(gameDir) : "";
    return { message: `${summary ? `${verdict}: ${summary}` : verdict}${shaders}` };
  }
  if (args.command === "playable") {
    prepare(false);
    if (args.build) (dependencies.build || buildGame)(gameDir, args.target, args.assertText);
    checkReleaseBuild(args.target, args.assertText);
    validateArtifact({ gameDir, artifactDir: artifactDirFor(gameDir, args.target, args.assertText), target: args.target, studioRoot: findStudioRoot(gameDir) });
    return { message: `playable proof passed (${args.target}${dependencies.validateArtifact ? ", game-owned artifact validator" : ""})` };
  }
  if (args.command === "portal-check") {
    const rows = portalCheck(gameDir, args.target, { artifactDir: (dir, target) => artifactDirFor(dir, target, args.assertText), gameArtifact: dependencies.portalArtifact || null, assertText: args.assertText });
    return { message: `portal-check passed for ${args.target} (${rows.map((row) => row.id).join(", ")})` };
  }
  if (args.command === "package") {
    const metadata = prepare(args.templateProof);
    const result = await packageReleased(args, metadata);
    return { message: `package passed: ${result.zipPath}`, result };
  }
  const metadata = prepare(args.templateProof);
  const memoryBudget = (dependencies.memoryBudget || readMemoryBudget)(gameDir);
  const summary = args.skipTests ? "" : await runTestSuites(gameDir, { nodeTest, nativeTest, nativeReleaseTest, selection: { mode: "all" }, verbose: args.verbose });
  const result = await packageReleased(args, metadata);
  const observation = await smokePackage({
    zipPath: result.zipPath, expectedTarget: args.target, mode: "full", frameExpectation: args.templateProof ? "blank" : "rendered",
    allowedRemoteUrls: remoteEndpoints(gameDir, args.target, { artifactDir: (dir, target) => artifactDirFor(dir, target, args.assertText) }),
    ...(memoryBudget ? { memoryBudget } : {}),
    ...(metadata.webReadinessAsset !== undefined ? {
      readinessAsset: metadata.webReadinessAsset, expectSdkReady: metadata.proof !== "reference-template",
    } : {}),
    ...(metadata.dependencies.features?.some(feature => feature.id === "startup-pack") ? { readinessAttempts: 10 } : {}),
  });
  const memory = memorySummary(observation?.memory);
  return { message: `verify passed: ${result.zipPath}${summary ? `; tests: ${summary}` : ""}${memory ? `; memory: ${memory}` : ""}`, result };
}

async function devapiExecutable(gameDir, build, dependencies) {
  const options = { devapi: true, gameTarget: dependencies.gameTarget };
  const { exe } = nativeBuildPlan(gameDir, options);
  if (!build) return exe;
  const native = dependencies.commands?.native;
  if (native) return String(await native(["--devapi"], { gameDir })).replace(/^built /, "").trim();
  buildNative(gameDir, options);
  return exe;
}

const SCENARIO_USAGE = "usage: node tools/game.mjs scenario [<name>... | <file.py>... | --all] [--size WxH[,WxH...]] [--no-pictures] [--no-build]";

// Without names it lists the game's scenarios; with them it plays each in a fresh game.
export function scenarioPlan(gameDir, argv) {
  const dir = join(gameDir, "devapi", "scenarios");
  const known = existsSync(dir) ? readdirSync(dir).filter((name) => /^[a-z0-9]\w*\.py$/.test(name)).map((name) => name.slice(0, -3)).sort() : [];
  const sizeAt = argv.indexOf("--size");
  const size = sizeAt < 0 ? null : argv[sizeAt + 1];
  if (sizeAt >= 0 && !/^\d+x\d+(,\d+x\d+)*$/.test(size ?? "")) throw new Error(SCENARIO_USAGE);
  if (sizeAt >= 0) argv = argv.toSpliced(sizeAt, 2);
  const unknownOption = argv.find((arg) => arg.startsWith("--") && !["--all", "--no-build", "--no-pictures"].includes(arg));
  if (unknownOption) throw new Error(`unknown option: ${unknownOption}\n${SCENARIO_USAGE}`);
  const names = argv.includes("--all") ? known : argv.filter((arg) => !arg.startsWith("--"));
  // A path plays a throwaway probe that is not worth keeping among the game's scenarios.
  const files = names.map((name) => name.endsWith(".py") ? resolve(gameDir, name) : join(dir, `${name}.py`));
  const missing = files.findIndex((file) => !existsSync(file));
  if (missing >= 0) throw new Error(`no scenario ${names[missing]}; there are: ${known.join(", ") || "none"}`);
  return { all: argv.includes("--all"), known, build: !argv.includes("--no-build"), pictures: !argv.includes("--no-pictures"), size, files };
}

async function playScenarios(gameDir, argv, dependencies) {
  const plan = scenarioPlan(gameDir, argv);
  if (plan.files.length === 0) {
    console.log(`scenarios in devapi/scenarios: ${plan.known.join(", ") || "none"}\n${SCENARIO_USAGE}`);
    return;
  }
  const exe = await devapiExecutable(gameDir, plan.build, dependencies);
  const { studioPythonPath } = await import("../dev_environment/python.mjs");
  run(studioPythonPath(resolve(TOOLS_DIR, "..", "..")), [join(TOOLS_DIR, "..", "runtime_automation", "scenario.py"), "--exe", exe, "--out", join(gameDir, "build", "scenarios"), "--windows", join(gameDir, "design", "ui_window_contracts.json"), ...(plan.all ? ["--all"] : []), ...(plan.size ? ["--size", plan.size] : []), ...(plan.pictures ? [] : ["--no-pictures"]), ...plan.files], gameDir, "game scenario");
}

// commands: the game's own extra commands, { name: async (argv, { gameDir }) => message }.
// They are tried before the shared ones, so a game can also replace one.
export async function main(argv = process.argv.slice(2), dependencies = {}) {
  try {
    usePinnedToolchain();
    const custom = dependencies.commands?.[argv[0]];
    if (custom) {
      // A game's own command may build or ship a release (a deploy, a publish);
      // the source half of the optimization gate runs before it too.
      assertReleaseSources({ gameDir: resolve(dependencies.gameDir), studioRoot: resolve(TOOLS_DIR, "..", "..") });
      console.log(await custom(argv.slice(1), { gameDir: resolve(dependencies.gameDir) }));
      return 0;
    }
    if (argv[0] === "scenario") {
      await playScenarios(resolve(dependencies.gameDir), argv.slice(1), dependencies);
      return 0;
    }
    const args = parseGameArgs(argv, { tiers: dependencies.testTiers });
    const result = await executeGameCommand(args, dependencies);
    console.log(result.message);
    return 0;
  } catch (error) {
    const extra = Object.keys(dependencies.commands || {});
    const message = String(error?.message || error);
    console.error(message.startsWith("usage:") && extra.length ? `${message}
game commands: ${extra.join(", ")}` : message);
    return message.startsWith("usage:") || message.startsWith("unknown option") ? 2 : 1;
  }
}
