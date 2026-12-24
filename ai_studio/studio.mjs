#!/usr/bin/env node

import { existsSync, readFileSync, readdirSync, statSync } from "node:fs";
import { availableParallelism } from "node:os";
import { enterVerifyQueue } from "./core_harness/validation/verify_queue.mjs";
import { dropForeignTree, emsdkEnvironment, resolveEmsdk, usePinnedToolchain } from "./game_tools/lib/toolchain.mjs";
import { basename, resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { spawn, spawnSync } from "node:child_process";

const ROOT = resolve(fileURLToPath(new URL("..", import.meta.url)));
const slash = (value) => String(value || "").replaceAll("\\", "/");
const NODE_TEST_CONCURRENCY = Math.min(8, availableParallelism());
const PYTHON_TEST_CONCURRENCY = Math.min(8, availableParallelism());
const CTEST_CONCURRENCY = String(Math.min(8, availableParallelism()));
// Stands for the ctest filter that a run without --release adds: only the core tier.
const CORE_TIER = "@core-tier";
const DOMAIN_CONCURRENCY = 3;
const NETWORK_INTEGRATION_TEST = "features/network-core/tests/integration.test.mjs";
const NETPROXY_TEST = "features/online-room/tools/netproxy/netproxy.test.mjs";
const BLENDER_TOOLS = "ai_studio/assets/tools/blender";
const PYTHON_RUN = ["node", "ai_studio/dev_environment/python_run.mjs"];
const pythonCommands = (files, { unittest = false } = {}) => files.map((file) => (
  unittest && !file.endsWith(".test.py") ? [...PYTHON_RUN, "-m", "unittest", file] : [...PYTHON_RUN, file]
));

const RUNTIME_LINUX_ITERATE = [
  "xvfb-run", "-a", "node", "ai_studio/dev_environment/python_run.mjs",
  "ai_studio/runtime_automation/iterate.py", "--no-capture", "--json",
];

const ROUTES = Object.freeze({
  game: {
    owner: "game-owned lifecycle",
    availability: "game-owned",
    commands: [
      { id: "create", availability: "shared", owner: "games/new_game.mjs", route: ["node", "games/new_game.mjs"] },
      { id: "doctor", availability: "game-owned", owner: "<game-root>/tools/game.mjs", route: ["node", "<game-root>/tools/game.mjs", "doctor"] },
      { id: "build", availability: "game-owned", owner: "<game-root>/tools/game.mjs", route: ["node", "<game-root>/tools/game.mjs", "build"] },
      { id: "run", availability: "game-owned", owner: "<game-root>/tools/game.mjs", route: ["node", "<game-root>/tools/game.mjs", "run"] },
      { id: "test", availability: "game-owned", owner: "<game-root>/tools/game.mjs", route: ["node", "<game-root>/tools/game.mjs", "test"] },
      { id: "playable", availability: "game-owned", owner: "<game-root>/tools/game.mjs", route: ["node", "<game-root>/tools/game.mjs", "playable"] },
      { id: "package", availability: "game-owned", owner: "<game-root>/tools/game.mjs", route: ["node", "<game-root>/tools/game.mjs", "package"], note: "build_web.mjs only builds; game.mjs owns final ZIP verification." },
      { id: "verify", availability: "game-owned", owner: "<game-root>/tools/game.mjs", route: ["node", "<game-root>/tools/game.mjs", "verify"] },
    ],
  },
  taskboard: { owner: "ai_studio/taskboard", surface: "/taskboard/", cli: ["node", "ai_studio/taskboard/cli.mjs"] },
  shaders: { owner: "ai_studio/shaders", cli: ["node", "ai_studio/shaders/cli.mjs"] },
  assets: {
    owner: "ai_studio/assets",
    surface: "/asset_viewer/",
    tools: {
      search: ["node", "ai_studio/assets/catalog/search.mjs"],
      intake: ["node", "ai_studio/assets/intake/stage.mjs"],
      meshy: ["node", "ai_studio/assets/tools/model/meshy/cli.mjs"],
    },
  },
});

export function nativeConfigureCommand(platform = process.platform, source = "templates/template", build = "native-debug") {
  return [
    "cmake", "-S", source, "-B", `${source}/build/${build}`, "-G", "Ninja",
    "-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++", "-DCMAKE_BUILD_TYPE=Debug",
    ...(platform === "linux" ? ["-DCMAKE_EXE_LINKER_FLAGS_DEBUG=-fsanitize=address,undefined"] : []),
  ];
}

const NATIVE_COMMANDS = [
  nativeConfigureCommand(),
  ["cmake", "--build", "templates/template/build/native-debug"],
  ["ctest", "--test-dir", "templates/template/build/native-debug", "--output-on-failure", "--parallel", CTEST_CONCURRENCY],
];
const FEATURE_NATIVE_COMMANDS = [
  nativeConfigureCommand(process.platform, "ai_studio/feature_testing/consumer", "feature-verify"),
  ["cmake", "--build", "ai_studio/feature_testing/consumer/build/feature-verify"],
  ["ctest", "--test-dir", "ai_studio/feature_testing/consumer/build/feature-verify", "--output-on-failure", "--parallel", CTEST_CONCURRENCY, CORE_TIER],
  // The DevAPI scene tests need the engine's DevAPI layer, which the plain build leaves out.
  [...nativeConfigureCommand(process.platform, "ai_studio/feature_testing/consumer", "feature-verify-devapi"), "-DGAME_DEVAPI_ENABLED=ON"],
  ["cmake", "--build", "ai_studio/feature_testing/consumer/build/feature-verify-devapi", "--target", "test_scenes_core_devapi"],
  ["ctest", "--test-dir", "ai_studio/feature_testing/consumer/build/feature-verify-devapi", "--output-on-failure",
    "--parallel", CTEST_CONCURRENCY, "--no-tests=error", "-R", "^(test_scenes_core_devapi|scenes_core_devapi_runtime_schema)$"],
];
// Release code is optimized for speed; a size flag in a template, feature or
// game tool fails here before any game builds it.
const RELEASE_OPT_FLAGS_COMMAND = ["node", "ai_studio/game_tools/release_opt_flags.mjs"];
const WEB_COMMANDS = [
  ["node", "templates/template/tools/build_web.mjs", "--preset", "wasm-release", "--target", "itch", "--no-debug-ui"],
  ["node", "-e", "const fs=require('node:fs'); for (const p of ['templates/template/build/wasm-release-itch/bin/game.js','templates/template/build/wasm-release-itch/bin/game.wasm','templates/template/build/wasm-release-itch/bin/assets/game.ntpack']) if (!fs.existsSync(p)) throw new Error('missing artifact '+p)"],
  ["node", "templates/template/tools/game.mjs", "verify", "--target", "itch", "--no-build", "--template-proof", "--skip-tests", "--out", "build/package-proof"],
];

const CHECKS = Object.freeze([
  { id: "studio.facade", testFiles: ["ai_studio/studio.test.mjs", "ai_studio/studio_ci.test.mjs"] },
  { id: "studio.config", testFiles: ["ai_studio/config.test.mjs"] },
  {
    id: "reference-template.native",
    commands: NATIVE_COMMANDS,
    nativeRoots: ["templates/template/tests"],
    releaseOnly: true,
  },
  { id: "reference-template.web", commands: WEB_COMMANDS, requiresEmsdk: true, releaseOnly: true },
  {
    id: "studio.architecture-map",
    testRoots: ["ai_studio/architecture_map"],
    commands: [["node", "ai_studio/architecture_map/validate_map.mjs", "--strict", "--report", "tmp/studio-verify-map-report.json"]],
  },
  {
    id: "studio.assets",
    testRoots: [
      "ai_studio/assets/catalog",
      "ai_studio/assets/gallery",
      "ai_studio/assets/intake",
      "ai_studio/assets/items_viewer",
      "ai_studio/assets/licenses",
      "ai_studio/assets/manifests",
      "ai_studio/assets/previews",
      "ai_studio/assets/sources",
      "ai_studio/assets/style_lock",
      "ai_studio/assets/tests",
      "ai_studio/assets/tools",
    ],
    commands: [["node", "ai_studio/assets/licenses/restricted_assets_guard.mjs"]],
  },
  { id: "studio.assets.python", pythonRoots: ["ai_studio/assets/tools"], except: [BLENDER_TOOLS], pythonUnittest: true },
  // Each test starts Blender; CI has none, so they run where these tools change.
  { id: "studio.assets.blender", pythonRoots: [BLENDER_TOOLS], pythonUnittest: true, whenChanged: BLENDER_TOOLS },
  {
    id: "studio.core-harness",
    testRoots: ["ai_studio/core_harness"],
    commands: [
      ["node", "ai_studio/core_harness/validation/doc_reference_check.mjs"],
      ["node", "ai_studio/core_harness/agent_surfaces/sync.mjs", "--check"],
    ],
  },
  { id: "studio.skills.python", pythonRoots: [".codex/skills"] },
  { id: "studio.dev-environment", testRoots: ["ai_studio/dev_environment"] },
  {
    id: "studio.shaders", testRoots: ["ai_studio/shaders"],
    commands: [["node", "ai_studio/shaders/check_shaders.mjs", "templates", "features", "ai_studio/feature_testing/consumer"]],
  },
  {
    id: "studio.runtime-automation",
    pythonRoots: ["ai_studio/runtime_automation"],
    testRoots: ["ai_studio/runtime_automation"],
  },
  {
    id: "studio.runtime-automation.live",
    commandsByPlatform: { linux: [RUNTIME_LINUX_ITERATE] },
    releaseOnly: true,
  },
  { id: "studio.shell", testRoots: ["ai_studio/studio_shell", "ai_studio/game_page"] },
  {
    id: "studio.taskboard",
    testRoots: ["ai_studio/taskboard"],
    commands: [["node", "ai_studio/taskboard/cli.mjs", "validate", "--json"]],
  },
  { id: "studio.workspace", testRoots: ["ai_studio/workspace"] },
  { id: "workspace.game-create", testFiles: ["games/new_game.test.mjs"] },
  { id: "features.contracts", testFiles: ["features/validate_contracts.test.mjs"], commands: [["node", "features/validate_contracts.mjs"], RELEASE_OPT_FLAGS_COMMAND] },
  { id: "features.node", testRoots: ["features"], except: [NETWORK_INTEGRATION_TEST, NETPROXY_TEST] },
  // Builds a bare consumer with engine curl and runs the timed wire checks (about 90 s): CI, not every edit.
  { id: "features.network-integration", testFiles: [NETWORK_INTEGRATION_TEST], releaseOnly: true },
  // Measures RTT medians on real timers: CI, not every edit.
  { id: "features.online-room-netproxy", testFiles: [NETPROXY_TEST], releaseOnly: true },
  { id: "features.online-room-tools", pythonRoots: ["features/online-room/tools"] },
  { id: "features.audio.web", testFiles: ["features/audio-core/tests/test_audio_web_library.mjs"] },
  {
    id: "features.native",
    commands: FEATURE_NATIVE_COMMANDS,
    nativeRoots: ["features", "ai_studio/feature_testing/consumer/tests"],
  },
  { id: "features.consumer", testRoots: ["ai_studio/feature_testing"], pythonRoots: ["ai_studio/feature_testing/consumer/devapi"] },
  {
    id: "features.audio.linux",
    commandsByPlatform: { linux: [["bash", "features/audio-core/tests/run_linux.sh"]] },
    releaseOnly: true,
  },
  { id: "features.platform-sdk", testFiles: ["features/platform-sdk/tests/platform_sdk.test.mjs"] },
  {
    id: "features.game-state",
    pythonRoots: ["features/game-state"],
    nativeRoots: ["features/game-state/tests"],
  },
  {
    id: "features.localization",
    pythonRoots: ["features/localization/scripts"],
    nativeRoots: ["features/localization/tests"],
  },
  { id: "features.software-cursor", nativeRoots: ["features/software-cursor/tests"] },
  {
    id: "features.test-goldens",
    testFiles: ["features/test-goldens/lib/test_goldens.test.mjs"],
    nativeRoots: ["features/test-goldens/tests"],
  },
  { id: "features.items-core", pythonRoots: ["features/items-core"] },
  { id: "features.progression-core", pythonRoots: ["features/progression-core"] },
  {
    id: "features.scenes-core",
    testFiles: [
      "features/scenes-core/tests/test_consumer_scene_contracts.mjs",
      "features/scenes-core/tests/test_scaffold_scene.mjs",
      "features/scenes-core/tests/test_scene_devapi_schema.mjs",
      "features/scenes-core/tests/test_scene_devapi_runtime_schema.mjs",
    ],
    nativeRoots: ["features/scenes-core/tests"],
  },
  { id: "reference-template", testRoots: ["templates/template/tools", "ai_studio/game_tools/tests"], commands: [RELEASE_OPT_FLAGS_COMMAND] },
  { id: "reference-template.python", pythonRoots: ["templates/template/devapi"] },
]);

const DOMAINS = Object.freeze([
  { id: "harness", checks: ["studio.facade", "studio.config", "studio.core-harness", "studio.skills.python", "studio.dev-environment", "studio.shaders"] },
  { id: "workspace", checks: ["studio.workspace", "workspace.game-create"] },
  { id: "architecture", checks: ["studio.architecture-map"] },
  { id: "shell", checks: ["studio.shell"] },
  { id: "assets", checks: ["studio.assets", "studio.assets.python", "studio.assets.blender"] },
  { id: "work-management", checks: ["studio.taskboard"] },
  { id: "design", checks: [] },
  { id: "runtime", checks: ["studio.runtime-automation", "studio.runtime-automation.live"] },
  { id: "features", checks: ["features.contracts", "features.node", "features.network-integration", "features.online-room-netproxy", "features.online-room-tools", "features.consumer", "features.audio.web", "features.native", "features.audio.linux", "features.platform-sdk", "features.game-state", "features.items-core", "features.progression-core", "features.scenes-core", "features.localization", "features.software-cursor", "features.test-goldens"] },
  { id: "template-release", checks: ["reference-template", "reference-template.python", "reference-template.native", "reference-template.web"] },
]);

const FULL_IDS = DOMAINS.map((domain) => domain.id);

function publicDomain(domain) {
  return {
    id: domain.id,
    checks: domain.checks.length,
    releaseProof: domain.checks.some((id) => CHECKS.find((check) => check.id === id)?.releaseOnly),
  };
}

export function describeStudio() {
  return {
    schema: "ai_studio.studio.describe.v1",
    exitSemantics: { pass: 0, failed: 1, blockedOrSetup: 2 },
    routes: ROUTES,
    verification: {
      execution: "owner-domains",
      domainConcurrency: DOMAIN_CONCURRENCY,
      nodeTestConcurrency: NODE_TEST_CONCURRENCY,
      changedSource: "git status --porcelain=v1 -z --untracked-files=all",
      gamePolicy: "games/<id> paths are never executed; games/new_game.* is the exact root exception",
      testInventory: "deterministic tests belong to one owner domain; internal checks are not public routing categories",
      domains: DOMAINS.map(publicDomain),
    },
  };
}

export function parsePorcelainZ(raw) {
  const records = String(raw || "").split("\0");
  const paths = [];
  for (let index = 0; index < records.length; index += 1) {
    const record = records[index];
    if (!record) continue;
    if (record.length < 4 || record[2] !== " ") throw new Error(`invalid git porcelain record: ${record}`);
    paths.push(slash(record.slice(3)));
    if (record[0] === "R" || record[0] === "C" || record[1] === "R" || record[1] === "C") {
      const other = records[++index];
      if (!other) throw new Error("invalid git porcelain rename record");
      paths.push(slash(other));
    }
  }
  return [...new Set(paths)];
}

function isGameOwned(path) {
  return /^games\/[^/]+\//.test(path);
}

function domainForPath(path) {
  if (path === "games/README.md" || /^games\/new_game[^/]*\.mjs$/.test(path)) return "workspace";
  if (isGameOwned(path)) return null;
  if (path === "ai_studio/tree.json" || path.startsWith("ai_studio/architecture_map/")) return "architecture";
  if (path.startsWith("ai_studio/assets/")) return "assets";
  if (path.startsWith("ai_studio/game_design/")) return "design";
  if (path.startsWith("ai_studio/runtime_automation/")) return "runtime";
  if (path.startsWith("ai_studio/studio_shell/") || path.startsWith("ai_studio/game_page/")) return "shell";
  if (path.startsWith("ai_studio/taskboard/")) return "work-management";
  if (path.startsWith("ai_studio/workspace/")) return "workspace";
  if (path.startsWith("ai_studio/feature_testing/")) return "features";
  if (path.startsWith("features/")) return "features";
  if (path.startsWith("templates/") || path.startsWith("ai_studio/game_tools/")) return "template-release";
  if (
    path === ".github/workflows/studio-verify.yml"
    || path.startsWith(".vscode/")
    || /^ai_studio\/studio(?:_ci)?(?:\.test)?\.mjs$/.test(path)
    || /^ai_studio\/config(?:\.test)?\.mjs$/.test(path)
    || /^ai_studio\/studio\.config(?:\.local)?\.json$/.test(path)
    || path.startsWith("ai_studio/core_harness/")
    || path.startsWith("ai_studio/dev_environment/")
    || path.startsWith("ai_studio/python/")
    || path.startsWith("ai_studio/shaders/")
    || path.startsWith(".codex/")
    || path.startsWith(".agents/")
    || path.startsWith(".claude/")
    || [".gitignore", "AGENTS.md", "CLAUDE.md", "README.md", "ai_studio/README.md"].includes(path)
  ) return "harness";
  throw new Error(`unowned shared path: ${path}`);
}

export function selectChangedDomains(paths) {
  const selected = new Set();
  for (const raw of paths || []) {
    const id = domainForPath(slash(raw).replace(/^\.\//, ""));
    if (id) selected.add(id);
  }
  return FULL_IDS.filter((id) => selected.has(id));
}

const DISCOVERY_IGNORES = new Set([
  ".git", ".mypy_cache", ".pytest_cache", ".ruff_cache", ".venv",
  "venv", "node_modules", "__pycache__", "build", "tmp",
]);

function walkMatchingFiles(root, relRoot, matches) {
  const absolute = resolve(root, relRoot);
  if (!existsSync(absolute)) return [];
  if (statSync(absolute).isFile()) return matches(absolute.split(/[\\/]/).at(-1)) ? [slash(relRoot)] : [];
  const out = [];
  for (const name of readdirSync(absolute).sort()) {
    if (DISCOVERY_IGNORES.has(name)) continue;
    const rel = slash(`${relRoot}/${name}`);
    const path = resolve(root, rel);
    if (statSync(path).isDirectory()) out.push(...walkMatchingFiles(root, rel, matches));
    else if (matches(name)) out.push(rel);
  }
  return out;
}

function nodeTestsForCheck(root, check) {
  return [
    ...(check.testFiles || []),
    ...(check.testRoots || []).flatMap((path) => walkMatchingFiles(root, path, (name) => name.endsWith(".test.mjs"))),
  ].filter((path) => existsSync(resolve(root, path)) && !(check.except || []).includes(path));
}

function pythonTestsForCheck(root, check) {
  return (check.pythonRoots || []).flatMap((path) => walkMatchingFiles(root, path, (name) => (
    /(?:^test_.+|.+_test|.+\.test)\.py$/.test(name)
  ))).filter((path) => !(check.except || []).some((skip) => path.startsWith(`${skip}/`)));
}

export function isDeterministicTestPath(path) {
  if (path === "games/new_game.test.mjs") return true;
  if (!/^(ai_studio|features|templates|\.codex\/skills)\//.test(path)) return false;
  return path.endsWith(".test.mjs") || /(?:^|\/)(?:test_[^/]+|[^/]+_test)\.py$/.test(path) || path.endsWith(".test.py") || /\/tests\/test_[^/]+\.c$/.test(path);
}

function suiteOwnsTest(suite, path) {
  if (suite.testFiles?.includes(path) || suite.pythonFiles?.includes(path)) return true;
  if (suite.testRoots?.some((root) => path.startsWith(`${root}/`)) && path.endsWith(".test.mjs")) return true;
  if (suite.pythonRoots?.some((root) => path.startsWith(`${root}/`)) && /(?:^|\/)(?:test_[^/]+|[^/]+_test|[^/]+\.test)\.py$/.test(path)) return true;
  if (suite.nativeRoots?.some((root) => path.startsWith(`${root}/`)) && /\/tests\/test_[^/]+\.c$/.test(path)) return true;
  return false;
}

function cmakeSourceCorpus(root, trackedPaths) {
  const read = (path) => readFileSync(resolve(root, path), "utf8").replace(/#.*$/gm, "");
  const common = trackedPaths
    .filter((path) => /^(?:(?:templates|features)\/[^/]+|ai_studio\/feature_testing\/consumer)\/(?:CMakeLists\.txt|cmake\/.+\.cmake)$/.test(path))
    .filter((path) => existsSync(resolve(root, path)))
    .map(read)
    .join("\n");
  const suites = new Map();
  for (const path of trackedPaths) {
    const feature = /^features\/([a-z0-9-]+)\/tests\/CMakeLists\.txt$/.exec(path)?.[1];
    if (!feature || !existsSync(resolve(root, path))) continue;
    const dir = feature.toUpperCase().replaceAll("-", "_") + "_DIR";
    const source = "${GAME_REPO_ROOT}/features/" + feature;
    if (!common.includes('add_subdirectory("' + source + '/tests"')
        && !(common.includes('set(' + dir + ' "' + source + '")')
          && common.includes('add_subdirectory("${' + dir + '}/tests"'))) continue;
    suites.set(feature, read(path));
  }
  return { common, suites };
}

function cmakeMentionsNativeTest({ common, suites }, testPath) {
  const escaped = basename(testPath).replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
  const literal = new RegExp(`(?:^|[^A-Za-z0-9_.-])${escaped}(?:$|[^A-Za-z0-9_.-])`);
  if (literal.test(common)) return true;
  const suite = suites.get(/^features\/([^/]+)\//.exec(testPath)?.[1]);
  if (!suite) return false;
  const commands = testPath.endsWith(".py") ? /\badd_test\([^)]*\)/g : /\b(?:add_executable|target_sources)\([^)]*\)/g;
  if (suite.match(commands)?.some((command) => literal.test(command))) return true;
  if (!testPath.endsWith(".c")) return false;
  // Some suites expand the executable name into its source file in CMake.
  const name = basename(testPath, ".c");
  if (!/^test_\w+$/.test(name)) return false;
  const buildsSource = (body, variable) => {
    const param = "${" + variable + "}";
    return body.match(commands)?.some((command) =>
      command.startsWith("add_executable(" + param + " ") && command.slice(0, -1).split(/\s+/).includes(param + ".c"));
  };
  for (const [, variable, names, body] of suite.matchAll(/foreach\((\w+)\s+([^)]+)\)([\s\S]*?)endforeach\(/g)) {
    if (/^IN\s+(?!ITEMS\b)/.test(names)) continue;
    if (names.split(/\s+/).includes(name) && buildsSource(body, variable)) return true;
  }
  for (const [, helper, variable, body] of suite.matchAll(/function\((\w+)\s+(\w+)\)([\s\S]*?)endfunction\(/g)) {
    if (buildsSource(body, variable)
        && new RegExp(`^\\s*${helper}\\(${name}(?:\\s|\\))`, "m").test(suite)) return true;
  }
  return false;
}

export function unassignedDeterministicTests(root = ROOT) {
  const repoRoot = resolve(root);
  const result = spawnSync("git", ["-c", `safe.directory=${slash(repoRoot)}`, "ls-files", "-z"], { cwd: repoRoot, encoding: "utf8", shell: false });
  if (result.error || result.status !== 0) throw new Error(result.error?.message || result.stderr || "git ls-files failed");
  const trackedPaths = result.stdout.split("\0").map(slash).filter(Boolean);
  const cmakeSources = cmakeSourceCorpus(repoRoot, trackedPaths);
  // A Python test under a native root counts as native only when CTest runs it.
  const ctestPython = (path) => /\/tests\/test_[^/]+\.py$/.test(path)
    && CHECKS.some((check) => check.nativeRoots?.some((nativeRoot) => path.startsWith(`${nativeRoot}/`)))
    && cmakeMentionsNativeTest(cmakeSources, path);
  return trackedPaths.filter(isDeterministicTestPath).filter((path) => (
    (!CHECKS.some((check) => suiteOwnsTest(check, path)) && !ctestPython(path))
    || (/\/tests\/test_[^/]+\.c$/.test(path) && !cmakeMentionsNativeTest(cmakeSources, path))
  ));
}

function tailOutput(value, maxLines = 40, maxBytes = 8192) {
  const lines = String(value || "").trimEnd().split(/\r?\n/).slice(-maxLines);
  return lines.join("\n").slice(-maxBytes);
}

function rollingAppend(current, chunk, limit = 8192) {
  return `${current}${chunk}`.slice(-limit);
}

export function runCommandBounded(command, args, options) {
  return new Promise((resolveResult) => {
    if (command === "cmake" || command === "ctest") {
      try {
        usePinnedToolchain();
        if (args[0] === "-S") dropForeignTree(resolve(options.root, args[args.indexOf("-B") + 1]));
      } catch (error) {
        resolveResult({ status: 2, setupError: true, tail: error.message });
        return;
      }
    }
    const child = spawn(command, args, { cwd: options.root, shell: false, env: process.env, stdio: ["ignore", "pipe", "pipe"] });
    let stdout = "";
    let stderr = "";
    const captured = () => stderr ? `${stdout}\n${stderr}` : stdout;
    child.stdout.on("data", (chunk) => { stdout = rollingAppend(stdout, chunk); });
    child.stderr.on("data", (chunk) => { stderr = rollingAppend(stderr, chunk); });
    child.on("error", (error) => resolveResult({ status: 2, setupError: true, tail: `${captured()}\n${error.message}` }));
    child.on("close", (status) => resolveResult({ status: status ?? 1, tail: captured() }));
  });
}

// Node and Python tests start compilers of their own. A missing tool is reported by the step that needs it.
function pinBuildTools(root) {
  try {
    usePinnedToolchain();
    const pinned = emsdkEnvironment(process.env, resolveEmsdk(process.env, root));
    for (const name of ["EMSDK", "EM_CONFIG", "EMSDK_PYTHON", "EMSDK_NODE"]) {
      if (pinned[name]) process.env[name] = pinned[name];
      else delete process.env[name];
    }
  } catch {}
}

export async function runOwnedDomain(domain, options = {}) {
  const root = resolve(options.root || ROOT);
  if (!options.runCommand) pinBuildTools(root);
  const platform = options.platform || process.platform;
  const includeRelease = options.includeRelease === true;
  const verificationMode = options.verificationMode || (includeRelease ? "domain" : "changed");
  const checks = [];
  for (const id of domain.checks) {
    const check = CHECKS.find((entry) => entry.id === id);
    if (!check) return { status: 2, setupError: true, stderr: `unknown check ${id} in ${domain.id}` };
    if (check.releaseOnly && !includeRelease) continue;
    if (check.whenChanged && !includeRelease && !(options.changedPaths || []).some((path) => path.startsWith(`${check.whenChanged}/`) && !path.endsWith(".md"))) continue;
    checks.push(check);
  }
  const selectedChecks = checks.filter((check) => !(check.changedOnly && verificationMode === "full"));

  for (const check of selectedChecks) {
    if (!check.requiresEmsdk) continue;
    const emsdk = process.env.EMSDK || "";
    const toolchain = emsdk ? resolve(emsdk, "upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake") : "";
    if (!emsdk || !existsSync(toolchain)) {
      return { status: 2, classification: "setup-blocked", code: "missing-emsdk", stderr: emsdk ? `missing Emscripten toolchain: ${toolchain}` : "EMSDK is required for template release proof" };
    }
  }

  const nodeTests = new Set(selectedChecks.flatMap((check) => nodeTestsForCheck(root, check)));
  const nodeSteps = [];
  const pythonSteps = [];
  const commandSteps = [];
  // The network integration build can starve Chrome startup and real-time RTT samples on hosted runners.
  const timed = [NETWORK_INTEGRATION_TEST, NETPROXY_TEST].filter((path) => nodeTests.delete(path));
  if (nodeTests.size) {
    nodeSteps.push({ owner: domain.id, command: process.execPath, args: ["--test", `--test-concurrency=${NODE_TEST_CONCURRENCY}`, ...nodeTests] });
  }
  if (timed.length) commandSteps.push({ owner: domain.id, command: process.execPath, args: ["--test", "--test-concurrency=1", ...timed] });
  for (const check of selectedChecks) {
    const pythonTests = pythonTestsForCheck(root, check);
    for (const [command, ...args] of pythonCommands(pythonTests, { unittest: check.pythonUnittest })) {
      pythonSteps.push({ owner: check.id, command, args });
    }
    for (const [command, ...args] of check.commandsByPlatform?.[platform] || check.commands || []) {
      commandSteps.push({ owner: check.id, command, args: args.flatMap((arg) => (
        arg !== CORE_TIER ? [arg] : includeRelease ? [] : ["-L", "^core$"]
      )) });
    }
  }

  if (nodeSteps.length + pythonSteps.length + commandSteps.length === 0) {
    return { status: 0, classification: "not-applicable", reason: "no deterministic technical checks" };
  }

  const runCommand = options.runCommand || ((command, args) => runCommandBounded(command, args, { root }));
  const runSteps = async (steps) => {
    for (const step of steps) {
      const result = await runCommand(step.command, step.args, { root });
      if (result.status !== 0) return { step, result };
    }
    return null;
  };
  // Python steps are separate processes, one per test file or batch: run them side by side.
  const runPool = async (steps, limit) => {
    let next = 0;
    let failure = null;
    const worker = async () => {
      while (!failure && next < steps.length) {
        const step = steps[next++];
        const result = await runCommand(step.command, step.args, { root });
        if (result.status !== 0 && !failure) failure = { step, result };
      }
    };
    await Promise.all(Array.from({ length: Math.min(limit, steps.length) }, worker));
    return failure;
  };
  const [nodeFailure, pythonFailure] = await Promise.all([
    runSteps(nodeSteps),
    runPool(pythonSteps, PYTHON_TEST_CONCURRENCY),
  ]);
  const failure = nodeFailure || pythonFailure || await runSteps(commandSteps);
  if (failure) {
    const { step, result } = failure;
    return {
      status: result.status,
      ...(result.setupError ? { setupError: true } : {}),
      stderr: `[${step.owner}]\n${result.tail || result.stderr || result.stdout || "check failed"}`,
    };
  }
  return { status: 0, stdout: "", stderr: "" };
}

function changedPaths(root) {
  const result = spawnSync("git", ["status", "--porcelain=v1", "-z", "--untracked-files=all"], { cwd: root, encoding: "utf8", shell: false });
  if (result.error || result.status !== 0) throw new Error(result.error?.message || result.stderr || "git status failed");
  return parsePorcelainZ(result.stdout);
}

export async function verifyStudio(options = {}, dependencies = {}) {
  const mode = options.mode;
  if (!["changed", "domain", "full"].includes(mode)) throw new Error("verify requires --changed, --domain <id[,id...]>, or --full");
  const root = resolve(options.root || ROOT);
  const readChangedPaths = dependencies.changedPaths || changedPaths;
  const ids = mode === "full"
    ? FULL_IDS
    : mode === "domain"
      ? [...new Set(String(options.domain || "").split(","))]
      : selectChangedDomains(options.paths || readChangedPaths(root));
  const unknown = mode === "domain" ? ids.filter((id) => !FULL_IDS.includes(id)) : [];
  if (unknown.length > 0) throw new Error(`unknown verification domain: ${unknown.map((id) => id || "<missing>").join(", ")}`);
  const results = new Array(ids.length);
  let cursor = 0;
  const release = mode === "full" || options.release === true;
  const touched = dependencies.runDomain || release ? [] : options.paths || readChangedPaths(root);
  const run = dependencies.runDomain || ((entry) => runOwnedDomain(entry, {
    root,
    includeRelease: release,
    changedPaths: touched,
    verificationMode: mode,
  }));
  const runNext = async () => {
    while (cursor < ids.length) {
      const index = cursor++;
      const id = ids[index];
    const startedAt = performance.now();
    const durationMs = () => Math.round((performance.now() - startedAt) * 1000) / 1000;
    const domain = DOMAINS.find((entry) => entry.id === id);
    const raw = await run(domain);
    if (raw.classification === "setup-blocked") {
        results[index] = { id, status: "blocked", code: raw.code || "setup", reason: raw.stderr || "domain setup is unavailable", durationMs: durationMs() };
      continue;
    }
    if (raw.classification === "not-applicable") {
      results[index] = { id, status: "not-applicable", reason: raw.reason, durationMs: durationMs() };
      continue;
    }
    if (raw.setupError) throw new Error(raw.stderr || `domain setup failed: ${domain.id}`);
    const status = raw.status === 0 ? "pass" : "fail";
      results[index] = { id, status, durationMs: durationMs(), ...(status === "fail" ? { tail: tailOutput(`${raw.stdout || ""}${raw.stderr || ""}`) } : {}) };
    }
  };
  await Promise.all(Array.from({ length: Math.min(DOMAIN_CONCURRENCY, ids.length) }, () => runNext()));
  const blocked = results.some((entry) => entry.status === "blocked");
  const failed = results.some((entry) => entry.status === "fail");
  const status = blocked ? "blocked" : failed ? "failed" : "pass";
  return {
    schema: "ai_studio.studio.verify.v2",
    mode,
    ...(mode === "domain" ? { domain: options.domain } : {}),
    status,
    ok: status === "pass",
    exitCode: blocked ? 2 : failed ? 1 : 0,
    domains: results,
  };
}

function parseCli(argv) {
  const [command, ...rest] = argv;
  const json = rest.includes("--json");
  const noWait = command === "verify" && rest.includes("--no-wait");
  const release = command === "verify" && rest.includes("--release");
  const args = rest.filter((arg) => arg !== "--json" && !(noWait && arg === "--no-wait") && !(release && arg === "--release"));
  if (command === "describe" && args.length === 0) return { command, json };
  if (command === "verify" && args.length === 1 && ["--changed", "--full"].includes(args[0])) return { command, json, noWait, release, mode: args[0].slice(2) };
  if (command === "verify" && args.length === 2 && args[0] === "--domain") return { command, json, noWait, release, mode: "domain", domain: args[1] };
  throw new Error("usage: node ai_studio/studio.mjs describe [--json] | verify (--changed|--domain <id[,id...]>|--full) [--release] [--no-wait] [--json]");
}

function printText(result) {
  if (result.schema === "ai_studio.studio.describe.v1") {
    console.log(Object.entries(result.routes).map(([id, route]) => `${id}\t${route.owner}`).join("\n"));
    return;
  }
  for (const domain of result.domains) {
    console.log(`${domain.status}\t${domain.id}\t${(domain.durationMs / 1000).toFixed(3)}s`);
    if (domain.tail) console.log(domain.tail.split(/\r?\n/).map((line) => `  ${line}`).join("\n"));
  }
  console.log(`${result.status}\t${result.mode}\t${result.domains.length} domains`);
}

function errorEnvelope(error) {
  const message = error?.message || String(error);
  const code = message.startsWith("usage:") || message.startsWith("verify requires") || message.startsWith("unknown verification domain") ? "usage" : "setup";
  return { schema: "ai_studio.studio.error.v1", ok: false, error: { code, message }, exitCode: 2 };
}

async function verifyQueued({ mode, domain, noWait, release }, dependencies) {
  const label = `verify ${domain || mode} (pid ${process.pid}, ${ROOT})`;
  const leave = noWait || !dependencies.enterQueue ? async () => {} : await dependencies.enterQueue({ label });
  try {
    return await verifyStudio({ mode, domain, release }, dependencies);
  } finally {
    await leave();
  }
}

export async function main(argv = process.argv.slice(2), dependencies = {}) {
  const wantsJson = argv.includes("--json");
  try {
    const args = parseCli(argv);
    const result = args.command === "describe" ? describeStudio() : await verifyQueued(args, dependencies);
    if (args.json) console.log(JSON.stringify(result));
    else printText(result);
    return args.command === "verify" ? result.exitCode : 0;
  } catch (error) {
    const envelope = errorEnvelope(error);
    if (wantsJson) console.log(JSON.stringify(envelope));
    else console.error(envelope.error.message);
    return 2;
  }
}

if (process.argv[1] && pathToFileURL(resolve(process.argv[1])).href === import.meta.url) {
  process.exitCode = await main(process.argv.slice(2), { enterQueue: enterVerifyQueue });
}
