import assert from "node:assert/strict";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import test from "node:test";

import { buildHookArg, checkResults, configureNative, missingHookArgs, seedKey } from "../lib/native_configure.mjs";

const ARGS = ["-S", "game", "-B", "", "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Debug", "-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++"];

function put(path, text) {
  mkdirSync(dirname(path), { recursive: true });
  writeFileSync(path, text);
}

function studio(run) {
  const root = mkdtempSync(join(tmpdir(), "native-configure-"));
  try {
    const gameDir = join(root, "games", "example");
    put(join(gameDir, "CMakeLists.txt"), "project(game LANGUAGES C)\nadd_executable(game a.c)\n");
    put(join(root, "external", "neotolis-engine", "deps", "curl", "CMakeLists.txt"), "check_include_file(\"stdint.h\"\n  HAVE_STDINT_H)\n");
    const versions = { cmake: "cmake 3.31", clang: "clang 19" };
    const spawn = (tool) => ({ status: 0, stdout: versions[/cmake/.test(tool) ? "cmake" : "clang"] });
    const env = { GAME_BUILD_CACHE: join(root, "cache"), PATH: "" };
    // Stands in for CMake: writes what a configured tree holds.
    const configure = (tree, { answer = "1", env: extra = {} } = {}) => {
      const buildDir = join(gameDir, "build", tree);
      const calls = [];
      configureNative({
        gameDir, studioRoot: root, spawn, env: { ...env, ...extra }, args: ARGS.with(3, buildDir),
        runCmake: (args) => {
          calls.push(args);
          put(join(buildDir, "CMakeFiles", "3.31", "CMakeSystem.cmake"), "system");
          put(join(buildDir, "CMakeFiles", "3.31", "CMakeCCompiler.cmake"), "compiler");
          put(join(buildDir, "CMakeFiles", "3.31", "CompilerIdC", "id.exe"), "binary");
          put(join(buildDir, "CMakeCache.txt"), `HAVE_STDINT_H:INTERNAL=${answer}\nGAME_TITLE:STRING=Example\n`);
        },
      });
      return { buildDir, args: calls[0], seeded: calls[0][0] === "-C" };
    };
    run({ root, gameDir, versions, spawn, env, configure });
  } finally {
    rmSync(root, { recursive: true, force: true });
  }
}

test("the second fresh tree starts from what the first one learned", () => studio(({ root, configure }) => {
  assert.equal(configure("one").seeded, false);
  const second = configure("two");
  assert.equal(second.seeded, true);
  const seed = readFileSync(second.args[1], "utf8");
  assert.match(seed, /HAVE_STDINT_H \[==\[1\]==\] CACHE INTERNAL/);
  assert.match(seed, /CMAKE_PLATFORM_INFO_INITIALIZED 1/);
  assert.doesNotMatch(seed, /GAME_TITLE/);
  assert.deepEqual(readdirSync(join(dirname(second.args[1]), "3.31")).sort(), ["CMakeCCompiler.cmake", "CMakeSystem.cmake"]);
  assert.deepEqual(readdirSync(join(root, "cache", "configure-seeds")).filter((name) => name.endsWith(".partial")), []);
}));

test("an existing tree keeps its own answers", () => studio(({ configure }) => {
  configure("one");
  assert.equal(configure("one").seeded, false);
}));

test("a damaged record is replaced", () => studio(({ configure }) => {
  configure("one");
  rmSync(configure("two").args[1]);
  assert.equal(configure("three").seeded, false);
  assert.equal(configure("four").seeded, true);
}));

test("GAME_CONFIGURE_SEED=0 neither uses nor stores a record", () => studio(({ root, configure }) => {
  configure("one", { env: { GAME_CONFIGURE_SEED: "0" } });
  assert.equal(existsSync(join(root, "cache")), false);
}));

test("a failed configure stores nothing", () => studio(({ root, gameDir, spawn, env }) => {
  assert.throws(() => configureNative({
    gameDir, studioRoot: root, spawn, env, args: ARGS.with(3, join(gameDir, "build", "bad")), runCmake: () => { throw new Error("cmake exited 1"); },
  }), /exited 1/);
  assert.equal(existsSync(join(root, "cache")), false);
}));

test("whatever can change an answer changes the key", () => studio(({ root, gameDir, versions, spawn, env }) => {
  const key = (args = ARGS, extra = {}) => seedKey(gameDir, args, { studioRoot: root, spawn, env: { ...env, ...extra } });
  const first = key();
  const repeated = (...values) => key([...ARGS, ...values.map((value) => `-DCMAKE_C_FLAGS=${value}`)]);
  assert.notEqual(repeated("-DA=1", "-DA=2"), repeated("-DA=2", "-DA=1"));
  const definitions = (value) => put(join(root, "features", "one", "CMakeLists.txt"), `set(VALUE\n  ${value})\nset(CMAKE_REQUIRED_DEFINITIONS \${VALUE})\n`);
  definitions("-DA=1");
  const before = key();
  definitions("-DA=2");
  assert.notEqual(key(), before);
  rmSync(join(root, "features"), { recursive: true });
  assert.equal(key(), first);
  assert.equal(key([...ARGS, "-DCMAKE_C_COMPILER_LAUNCHER=ccache"]), first);
  assert.equal(key(ARGS.with(1, "another/checkout").with(3, "another/tree")), first);
  assert.notEqual(key([...ARGS, "-DGAME_OPTION=ON"]), first);
  assert.notEqual(key(ARGS.with(5, "Ninja Multi-Config")), first);
  assert.notEqual(key(ARGS, { UCRTVersion: "10.0.1" }), first);
  assert.notEqual(key([...ARGS, "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded"]), first);
  assert.notEqual(key(ARGS, { CFLAGS: "-m32" }), first);
  versions.clang = "clang 20";
  assert.notEqual(key(), first);
  versions.clang = "clang 19";
  put(join(root, "external", "neotolis-engine", "deps", "curl", "CMakeLists.txt"), "check_include_file(\"stdint.h\"\n  HAVE_OTHER_H)\n");
  assert.notEqual(key(), first);
}));

test("a compiler that does not answer turns the record off", () => studio(({ root, gameDir, env }) => {
  assert.equal(seedKey(gameDir, ARGS, { studioRoot: root, env, spawn: () => ({ error: new Error("ENOENT") }) }), "");
}));

test("only check answers and tool paths are recorded", () => {
  assert.deepEqual(checkResults("CMAKE_STRIP:FILEPATH=C:/llvm/strip.exe\r\nPYTHON:FILEPATH=C:/python.exe"),
    ["set(CMAKE_STRIP [==[C:/llvm/strip.exe]==] CACHE FILEPATH \"\")"]);
});

test("only a tree that caches the game's own sources needs the hook", () => {
  const cached = "CMAKE_C_COMPILER_LAUNCHER:STRING=C:/tools/ccache.exe\n";
  assert.deepEqual(missingHookArgs(cached), [buildHookArg()]);
  assert.deepEqual(missingHookArgs(`${cached}${buildHookArg().slice(2).replace("=", ":UNINITIALIZED=")}\r\n`), []);
  assert.deepEqual(missingHookArgs("CMAKE_C_COMPILER_LAUNCHER:STRING=\n"), []);
});
