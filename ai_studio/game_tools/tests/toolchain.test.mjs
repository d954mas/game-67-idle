import assert from "node:assert/strict";
import { existsSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { delimiter, join } from "node:path";
import test from "node:test";

import { dropForeignTree, foreignTree, usePinnedToolchain } from "../lib/toolchain.mjs";

const versions = { LLVM_VERSION: "23.1", CMAKE_VERSION: "4.4.5", NINJA_VERSION: "1.13.2" };

test("the pinned tools come first on PATH, once", () => {
  const env = { Path: ["C:/old", "C:/other"].join(delimiter) };
  const options = { home: "home", platform: "win32", exists: () => true, versions };
  usePinnedToolchain(usePinnedToolchain(env, options), options);
  const dirs = env.Path.split(delimiter);
  assert.equal(dirs.length, 5);
  assert.match(dirs[0], /llvm-23\.1.bin$/);
  assert.deepEqual(dirs.slice(3), ["C:/old", "C:/other"]);
  assert.equal(env.PATH, undefined);
});

test("a missing pinned tool stops Windows builds and leaves Linux images alone", () => {
  const options = { home: "home", exists: (path) => !path.includes("ninja"), versions };
  assert.throws(() => usePinnedToolchain({ PATH: "" }, { ...options, platform: "win32" }), /ninja-1\.13\.2: install with/);
  assert.deepEqual(usePinnedToolchain({ PATH: "/usr/bin" }, { ...options, platform: "linux" }), { PATH: "/usr/bin" });
});

test("a tree of other tools starts over, one of the pinned tools stays", () => {
  const dir = mkdtempSync(join(tmpdir(), "toolchain-"));
  const tree = ({ cmake = "4.4.5", ninja = "1.13.2", clang = "23.1" } = {}) => {
    mkdirSync(join(dir, "CMakeFiles", cmake), { recursive: true });
    const [major, minor, patch] = cmake.split(".");
    writeFileSync(join(dir, "CMakeCache.txt"), `CMAKE_CACHE_MAJOR_VERSION:INTERNAL=${major}\nCMAKE_CACHE_MINOR_VERSION:INTERNAL=${minor}\nCMAKE_CACHE_PATCH_VERSION:INTERNAL=${patch}\nCMAKE_MAKE_PROGRAM:FILEPATH=C:/t/ninja-${ninja}/ninja.exe\n`);
    writeFileSync(join(dir, "CMakeFiles", cmake, "CMakeCCompiler.cmake"), `set(CMAKE_C_COMPILER_VERSION "${clang}")\n`);
    writeFileSync(join(dir, "saves.txt"), "kept");
  };
  try {
    tree();
    assert.equal(foreignTree(dir, versions), "");
    assert.equal(dropForeignTree(dir, { platform: "win32", versions }), false);
    for (const [old, reason] of [[{ clang: "19.1" }, /clang 19\.1/], [{ ninja: "1.12.1" }, /Ninja/], [{ cmake: "3.31.6" }, /CMake 3\.31\.6/]]) {
      tree(old);
      assert.match(foreignTree(dir, versions), reason);
      assert.equal(dropForeignTree(dir, { platform: "win32", versions }), true);
      assert.equal(existsSync(join(dir, "CMakeCache.txt")) || existsSync(join(dir, "CMakeFiles")), false);
      assert.equal(existsSync(join(dir, "saves.txt")), true);
    }
    assert.equal(foreignTree(dir, versions), "");
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});
