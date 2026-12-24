import { spawnSync } from "node:child_process";
import { createHash } from "node:crypto";
import { copyFileSync, existsSync, mkdirSync, readFileSync, readdirSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { homedir } from "node:os";
import { delimiter, dirname, join, relative, resolve } from "node:path";
import { fileURLToPath } from "node:url";

// A fresh configure spends most of its time asking the toolchain the same questions: which
// compiler this is, whether a header exists, how wide off_t is. The answers depend only on the
// tools, their flags and the scripts that ask, so the first tree records them under a key made
// of those, and every later tree of any game or workspace starts from the record.
// GAME_CONFIGURE_SEED=0 configures without it.

const STUDIO_ROOT = resolve(dirname(fileURLToPath(import.meta.url)), "..", "..", "..");
const BUILD_HOOK = join(STUDIO_ROOT, "ai_studio", "game_tools", "cmake", "native_build.cmake");
const HOOK_VARIABLE = "CMAKE_PROJECT_TOP_LEVEL_INCLUDES";
const CHECK_RESULT = /^((?:HAVE|SIZEOF|CMAKE_HAVE|THREADS_HAVE)_\w+|CMAKE_EXECUTABLE_FORMAT):(INTERNAL)=(.*)$/;
// Compiler detection finds these beside the compiler; the compiler files do not carry them all.
const TOOL_PATH = /^(CMAKE_(?:ADDR2LINE|AR|DLLTOOL|LINKER|MT|NM|OBJCOPY|OBJDUMP|RANLIB|READELF|STRIP|TAPI|(?:C|CXX)_COMPILER_(?:AR|RANLIB|CLANG_SCAN_DEPS))):(FILEPATH)=(.*)$/;
const COMPILER_FILE = /^CMake(?:System|(?:C|CXX|RC)Compiler)\.cmake$/;
const CHECKS_FILE = "checks.cmake";
const KEY_ENVIRONMENT = ["WindowsSdkDir", "WindowsSdkVersion", "WindowsSDKLibVersion", "UniversalCRTSdkDir", "UCRTVersion", "VCINSTALLDIR", "VCToolsVersion", "VCToolsInstallDir",
  "INCLUDE", "LIB", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "CC", "CXX", "RC", "CFLAGS", "CXXFLAGS", "LDFLAGS", "CMAKE_GENERATOR", "CMAKE_TOOLCHAIN_FILE", "CMAKE_PREFIX_PATH"];

const forCmake = (path) => path.replaceAll("\\", "/");

function cacheRoot(env) {
  if (env.GAME_BUILD_CACHE) return env.GAME_BUILD_CACHE;
  if (process.platform === "win32" && env.LOCALAPPDATA) return join(env.LOCALAPPDATA, "game-build-cache");
  return join(env.XDG_CACHE_HOME || join(homedir(), ".cache"), "game-build-cache");
}

function names(dir) {
  try { return readdirSync(dir, { withFileTypes: true }).sort((a, b) => (a.name < b.name ? -1 : 1)); }
  catch { return []; }
}

function scriptsUnder(dir, depth, found = []) {
  for (const entry of names(dir)) {
    const path = join(dir, entry.name);
    if (entry.isDirectory()) {
      if (depth > 0 && !/^(?:\.git|build|node_modules)$/.test(entry.name)) scriptsUnder(path, depth - 1, found);
    } else if (entry.name === "CMakeLists.txt" || entry.name.endsWith(".cmake")) found.push(path);
  }
  return found;
}

function resolveTool(name, env) {
  if (/[\\/]/.test(name)) return name;
  const path = env.PATH ?? env.Path ?? "";
  for (const dir of path.split(delimiter)) {
    const candidate = join(dir, process.platform === "win32" && !/\.exe$/i.test(name) ? `${name}.exe` : name);
    if (dir && existsSync(candidate)) return candidate;
  }
  return name;
}

// clang takes headers and libraries from the newest toolset and SDK it finds installed.
function installedToolsets(env) {
  if (process.platform !== "win32") return [];
  const found = [];
  for (const programs of [env.ProgramFiles, env["ProgramFiles(x86)"]].filter(Boolean)) {
    const studio = join(programs, "Microsoft Visual Studio");
    for (const year of names(studio)) for (const edition of names(join(studio, year.name))) {
      for (const tools of names(join(studio, year.name, edition.name, "VC", "Tools", "MSVC"))) found.push(join(studio, year.name, edition.name, tools.name));
    }
    for (const sdk of names(join(programs, "Windows Kits", "10", "Lib"))) found.push(join(programs, sdk.name));
  }
  return found;
}

const argValue = (args, name) => args.findLast((arg) => arg.startsWith(`-D${name}=`) || arg.startsWith(`-D${name}:`))?.split("=").slice(1).join("=");

export function seedKey(gameDir, args, { env = process.env, spawn = spawnSync, studioRoot = STUDIO_ROOT } = {}) {
  const hash = createHash("sha256");
  const feed = (value) => hash.update(`${Buffer.byteLength(value)}:${value}`);
  feed(`${process.platform} ${process.arch}`);
  for (const tool of ["cmake", argValue(args, "CMAKE_C_COMPILER") || "cc", argValue(args, "CMAKE_CXX_COMPILER") || "c++"]) {
    const path = resolveTool(tool, env);
    const result = spawn(path, ["--version"], { encoding: "utf8", shell: false, env });
    if (result.error || result.status !== 0) return "";
    feed(forCmake(path));
    feed(result.stdout);
  }
  for (const name of KEY_ENVIRONMENT) feed(`${name}=${env[name] || ""}`);
  installedToolsets(env).forEach(feed);
  // CMake looks these up on PATH, not beside the compiler.
  for (const tool of ["rc", "llvm-rc", "mt", "llvm-mt", "lld-link", "ninja"]) feed(forCmake(resolveTool(tool, env)));
  // Everything but where the checkout and the tree lie and what only wraps the compiler.
  args.filter((_, index) => !["-S", "-B"].includes(args[index - 1])).filter((arg) => !/^-DCMAKE_(?:\w+_COMPILER_LAUNCHER|PROJECT_)/.test(arg)).forEach(feed);
  const engine = join(studioRoot, "external", "neotolis-engine");
  const scripts = [
    ...scriptsUnder(engine, 0), ...scriptsUnder(join(engine, "cmake"), 1), ...scriptsUnder(join(engine, "deps"), 4),
    ...scriptsUnder(join(studioRoot, "features"), 2),
    ...scriptsUnder(gameDir, 0), ...scriptsUnder(join(gameDir, "cmake"), 3), ...scriptsUnder(join(gameDir, "src"), 3),
  ];
  // Whole scripts: picking out the lines that matter would miss a value set through a variable.
  for (const path of scripts) {
    feed(forCmake(relative(studioRoot, path)));
    feed(readFileSync(path, "utf8").replaceAll("\r\n", "\n"));
  }
  return hash.digest("hex").slice(0, 32);
}

export function checkResults(cacheText) {
  return cacheText.split(/\r?\n/).map((line) => CHECK_RESULT.exec(line) || TOOL_PATH.exec(line)).filter(Boolean)
    .map(([, name, type, value]) => `set(${name} [==[${value}]==] CACHE ${type} "")`);
}

function compilerDir(buildDir) {
  const root = join(buildDir, "CMakeFiles");
  const version = names(root).find((entry) => entry.isDirectory() && existsSync(join(root, entry.name, "CMakeSystem.cmake")));
  return version ? join(root, version.name) : "";
}

function restoreSeed(seed, buildDir) {
  const versions = names(seed).filter((entry) => entry.isDirectory());
  for (const version of versions) {
    const target = join(buildDir, "CMakeFiles", version.name);
    mkdirSync(target, { recursive: true });
    for (const file of names(join(seed, version.name))) copyFileSync(join(seed, version.name, file.name), join(target, file.name));
  }
  return ["-C", join(seed, CHECKS_FILE)];
}

function recordSeed(seed, buildDir) {
  const compilers = compilerDir(buildDir);
  if (!compilers || existsSync(seed)) return;
  const partial = `${seed}.${process.pid}.partial`;
  try {
    const target = join(partial, compilers.split(/[\\/]/).at(-1));
    mkdirSync(target, { recursive: true });
    for (const file of names(compilers)) if (COMPILER_FILE.test(file.name)) copyFileSync(join(compilers, file.name), join(target, file.name));
    // CMake discards compiler files found in a tree it does not know to be initialized.
    writeFileSync(join(partial, CHECKS_FILE), [
      "set(CMAKE_PLATFORM_INFO_INITIALIZED 1 CACHE INTERNAL \"\")",
      ...checkResults(readFileSync(join(buildDir, "CMakeCache.txt"), "utf8")), "",
    ].join("\n"));
    renameSync(partial, seed);
  } catch (error) {
    // Another build may have stored the same key first, and an unwritable store only costs time.
    try { rmSync(partial, { recursive: true, force: true, maxRetries: 3, retryDelay: 50 }); } catch { /* an antivirus may still hold a file */ }
    if (!existsSync(seed)) console.warn(`configure seed not stored: ${error.message}`);
  }
}

export const buildHookArg = () => `-D${HOOK_VARIABLE}=${forCmake(BUILD_HOOK)}`;

// Runs `cmake <args>` for a PC tree of a game; args carry -B and the compilers.
export function configureNative({ gameDir, args, runCmake, env = process.env, studioRoot = STUDIO_ROOT, spawn = spawnSync }) {
  const buildDir = resolve(gameDir, args[args.indexOf("-B") + 1]);
  const fresh = !existsSync(join(buildDir, "CMakeCache.txt"));
  const key = fresh && env.GAME_CONFIGURE_SEED !== "0" ? seedKey(gameDir, args, { env, spawn, studioRoot }) : "";
  const seed = key && join(cacheRoot(env), "configure-seeds", key);
  // A partly cleaned store must not break every later tree with this key.
  if (seed && existsSync(seed) && !existsSync(join(seed, CHECKS_FILE))) rmSync(seed, { recursive: true, force: true });
  const start = seed && existsSync(seed) ? restoreSeed(seed, buildDir) : [];
  runCmake([...start, ...args, buildHookArg()]);
  if (seed) recordSeed(seed, buildDir);
}

// A tree made before the build hook, or by a plain cmake call, that sends the game's own
// sources through the compiler cache; one reconfigure fixes it.
export function missingHookArgs(cacheText) {
  const cached = /^CMAKE_C(?:XX)?_COMPILER_LAUNCHER:\w+=.*s?ccache/im.test(cacheText);
  // The drive letter's case follows how the shell entered the folder.
  const same = (a, b) => (process.platform === "win32" ? a.toLowerCase() === b.toLowerCase() : a === b);
  const hooked = same(cacheText.match(new RegExp(`^${HOOK_VARIABLE}:\\w+=(.*?)\\r?$`, "m"))?.[1] || "", forCmake(BUILD_HOOK));
  return cached && !hooked ? [buildHookArg()] : [];
}
