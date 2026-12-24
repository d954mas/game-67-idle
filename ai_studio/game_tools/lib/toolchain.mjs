import { existsSync, readFileSync, readdirSync, rmSync } from "node:fs";
import { homedir } from "node:os";
import { delimiter, dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

// The engine pins the compiler, CMake and Ninja (.toolchain-versions) and its setup script
// installs them side by side by version. Everything the game CLI starts finds those first on
// PATH; cmake/build_tree.cmake refuses a tree configured with anything else.

const STUDIO_ROOT = resolve(dirname(fileURLToPath(import.meta.url)), "..", "..", "..");
const TOOLS = [["LLVM", "llvm", "bin"], ["CMAKE", "cmake", "bin"], ["NINJA", "ninja", ""]];

export function pinnedVersions(studioRoot = STUDIO_ROOT) {
  const path = join(studioRoot, "external", "neotolis-engine", ".toolchain-versions");
  if (!existsSync(path)) return {}; // an engine from before the pins
  const text = readFileSync(path, "utf8");
  return Object.fromEntries([...text.matchAll(/^([A-Z0-9_]+)=(\S+)/gm)].map(([, name, value]) => [name, value]));
}

export function usePinnedToolchain(env = process.env, { studioRoot = STUDIO_ROOT, home = homedir(), platform = process.platform, exists = existsSync, versions = pinnedVersions(studioRoot) } = {}) {
  if (!versions.LLVM_VERSION) return env;
  const installs = TOOLS.map(([key, name, bin]) => ({ name: `${name}-${versions[`${key}_VERSION`]}`, bin }));
  const root = join(home, ".neotolis", "toolchain");
  const missing = installs.filter(({ name }) => !exists(join(root, name, ".installed")));
  if (missing.length) {
    // Linux builds are the room servers' and CI's, whose images bring their own compiler.
    if (platform !== "win32") return env;
    throw new Error(`the engine pins ${missing.map(({ name }) => name).join(", ")}: install with python external/neotolis-engine/scripts/setup_toolchain.py llvm build`);
  }
  const key = Object.keys(env).find((name) => name.toUpperCase() === "PATH") || "PATH";
  const dirs = installs.map(({ name, bin }) => join(root, name, bin));
  env[key] = [...dirs, ...(env[key] || "").split(delimiter).filter((dir) => dir && !dirs.includes(dir))].join(delimiter);
  return env;
}

export const emsdkToolchainFile = (emsdk) => join(emsdk, "upstream", "emscripten", "cmake", "Modules", "Platform", "Emscripten.cmake");

function emsdkVersion(emsdk, read) {
  try {
    return JSON.parse(read(join(emsdk, "upstream", "emscripten", "emscripten-version.txt"), "utf8"));
  } catch {
    return "";
  }
}

// The engine pins one Emscripten (.toolchain-versions) and its setup script installs it
// under ~/.neotolis/toolchain. A machine-wide EMSDK may name another release, so it is
// used only when it is that release; NT_EMSDK names an emsdk to use regardless.
export function resolveEmsdk(environment, studioRoot, { platform = process.platform, home = homedir(), exists = existsSync, read = readFileSync } = {}) {
  if (environment.NT_EMSDK) return environment.NT_EMSDK;
  const versionsFile = join(studioRoot, "external", "neotolis-engine", ".toolchain-versions");
  const pin = exists(versionsFile) ? (/^EMSDK_VERSION=(\S+)/m.exec(read(versionsFile, "utf8"))?.[1] || "") : "";
  if (!pin) return environment.EMSDK || (platform === "win32" && exists("C:/develop/emsdk") ? "C:/develop/emsdk" : "");
  const installed = join(home, ".neotolis", "toolchain", `emsdk-${pin}`);
  if (exists(emsdkToolchainFile(installed))) return installed.replace(/\\/g, "/");
  if (environment.EMSDK && emsdkVersion(environment.EMSDK, read) === pin) return environment.EMSDK;
  throw new Error(`the engine pins Emscripten ${pin}: install it with python external/neotolis-engine/scripts/setup_toolchain.py emsdk, or set NT_EMSDK to an emsdk to build with`);
}

// emcc reads the config and the Python/Node a global `emsdk activate` exported; with
// another emsdk they would run this one's compiler on that one's runtime.
export function emsdkEnvironment(environment, emsdk) {
  if (!emsdk) return { ...environment };
  const env = { ...environment, EMSDK: emsdk, EM_CONFIG: join(emsdk, ".emscripten") };
  if (environment.EMSDK !== emsdk) {
    delete env.EMSDK_PYTHON;
    delete env.EMSDK_NODE;
  }
  return env;
}

// A failed configure leaves a cache but no build.ninja.
export const treeConfigured = (buildDir) => ["CMakeCache.txt", "build.ninja"].every((name) => existsSync(join(buildDir, name)));

// Why the tree cannot be built on with the pinned tools, or "".
export function foreignTree(buildDir, versions = pinnedVersions()) {
  const cachePath = join(buildDir, "CMakeCache.txt");
  if (!existsSync(cachePath)) return "";
  const cache = readFileSync(cachePath, "utf8");
  const entry = (name) => new RegExp(`^${name}:\\w+=(.*?)\\r?$`, "m").exec(cache)?.[1] || "";
  const cmake = ["MAJOR", "MINOR", "PATCH"].map((part) => entry(`CMAKE_CACHE_${part}_VERSION`)).join(".");
  if (cmake !== versions.CMAKE_VERSION) return `CMake ${cmake}`;
  const ninja = entry("CMAKE_MAKE_PROGRAM");
  if (!ninja.replaceAll("\\", "/").includes(`/ninja-${versions.NINJA_VERSION}/`)) return `Ninja at ${ninja}`;
  let compiler = "";
  try { compiler = readFileSync(join(buildDir, "CMakeFiles", cmake, "CMakeCCompiler.cmake"), "utf8"); } catch { return "no compiler record"; }
  const version = /CMAKE_C_COMPILER_VERSION "([^"]*)"/.exec(compiler)?.[1];
  // An Emscripten tree is held to its own pin by the web build.
  return /Emscripten|emcc/i.test(compiler) || version === versions.LLVM_VERSION ? "" : `clang ${version}`;
}

// Objects of another compiler must not survive under a new cache, so the tree starts over.
export function dropForeignTree(buildDir, { platform = process.platform, versions } = {}) {
  const pinned = versions || pinnedVersions();
  if (platform !== "win32" || !pinned.LLVM_VERSION) return false;
  const reason = foreignTree(buildDir, pinned);
  if (!reason) return false;
  console.log(`${buildDir} was configured with ${reason}; configuring it anew with the pinned tools`);
  for (const name of readdirSync(buildDir)) {
    if (/^(?:CMakeCache\.txt|CMakeFiles|build\.ninja|\.ninja_deps|\.ninja_log)$/.test(name)) rmSync(join(buildDir, name), { recursive: true, force: true, maxRetries: 3, retryDelay: 100 });
  }
  return true;
}
