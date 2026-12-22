import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join, resolve } from "node:path";
import test from "node:test";

const cmake = resolve(import.meta.dirname, "../feature_testing/consumer/cmake");

test("codegen selects Studio Python by host platform for Emscripten builds", () => {
  const text = readFileSync(join(cmake, "GameCodegen.cmake"), "utf8");
  assert.match(text, /if\(CMAKE_HOST_WIN32\)/);
  assert.doesNotMatch(text, /if\(WIN32\)/);
});

test("every native test executable of the feature consumer runs under the sanitizers", () => {
  const tests = readFileSync(join(cmake, "GameTests.cmake"), "utf8");
  const nativeTests = tests.slice(0, tests.indexOf("\nif(EMSCRIPTEN)"));
  const executableTargets = [...nativeTests.matchAll(/^\s*add_executable\(([^\s\)]+)/gm)]
    .map((match) => match[1])
    .filter((name) => !name.includes("$") && !["test_focus_prompt", "test_game_asset_paths", "test_platform_hooks", "write_audio_test_fixture"].includes(name))
    .sort();
  const sanitizerSection = nativeTests.slice(
    nativeTests.indexOf("set(GAME_NATIVE_TEST_TARGETS"),
    nativeTests.indexOf("foreach(_test_target IN LISTS GAME_NATIVE_TEST_TARGETS"),
  );
  const sanitizerTargets = [...new Set(
    [...sanitizerSection.matchAll(/\b(?:test|benchmark)_[A-Za-z0-9_]+\b/g)].map((match) => match[0]),
  )].sort();
  const sanitizerTargetSet = new Set(sanitizerTargets);
  for (const target of executableTargets) {
    assert.ok(sanitizerTargetSet.has(target), `native test executable lacks sanitizer runtime: ${target}`);
  }
  for (const suite of ["lifecycle", "navigation", "ordering", "presentation"]) {
    assert.ok(
      sanitizerTargetSet.has(`test_scenes_core_${suite}`),
      `generated scenes-core suite lacks sanitizer runtime: ${suite}`,
    );
  }
  assert.match(tests, /foreach\(_test_target IN LISTS GAME_NATIVE_TEST_TARGETS\)[\s\S]*nt_set_sanitizer_flags\(\$\{_test_target\}\)/);
});
