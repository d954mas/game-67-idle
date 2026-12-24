import assert from 'node:assert/strict';
import { mkdtempSync, writeFileSync, readFileSync, mkdirSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { spawnSync } from 'node:child_process';
import test from 'node:test';
import { createHash } from 'node:crypto';
import { usePinnedToolchain } from '../../../ai_studio/game_tools/lib/toolchain.mjs';

usePinnedToolchain();

const feature = resolve(dirname(fileURLToPath(import.meta.url)), '..').replaceAll('\\', '/');

function run(command, args, cwd) {
  const r = spawnSync(command, args, { cwd, encoding: 'utf8' });
  assert.equal(r.status, 0, `${command} ${args.join(' ')}\n${r.error || ''}\n${r.stdout}\n${r.stderr}`);
  return r.stdout;
}

test('C-only consumer links navigation targets and passes C11 suite', () => {
  const dir = mkdtempSync(join(tmpdir(), 'nt-navigation-'));
  try {
    writeFileSync(
      join(dir, 'CMakeLists.txt'),
      `cmake_minimum_required(VERSION 3.25)
project(consumer VERSION 9.8.7 LANGUAGES C)
include("${feature}/cmake/Navigation.cmake")
add_executable(proof "${feature}/tests/test_navigation.c")
set_target_properties(proof PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
navigation_enable(proof)
navigation_enable(proof)
navigation_bake_enable(proof)
add_subdirectory(second)
if(NOT PROJECT_VERSION STREQUAL "9.8.7")
  message(FATAL_ERROR "Feature changed consumer project version")
endif()
enable_testing()
add_test(NAME navigation COMMAND proof)
set_tests_properties(navigation PROPERTIES LABELS core)
`
    );
    mkdirSync(join(dir, 'second'));
    writeFileSync(
      join(dir, 'second/CMakeLists.txt'),
      `include("${feature}/cmake/Navigation.cmake")
add_library(second STATIC "${feature}/tests/test_navigation.c")
navigation_enable(second PUBLIC)
navigation_bake_enable(second)
`
    );
    const args = ['-S', dir, '-B', join(dir, 'build'), '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Debug'];
    if (process.env.CC) { args.push(`-DCMAKE_C_COMPILER=${process.env.CC}`); }
    if (process.env.CXX) { args.push(`-DCMAKE_CXX_COMPILER=${process.env.CXX}`); }
    run('cmake', args, dir);
    run('cmake', ['--build', join(dir, 'build')], dir);
    run('ctest', ['--test-dir', join(dir, 'build'), '--output-on-failure'], dir);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

test('vendored Recast/Detour subset matches pinned SHA-256 integrity record', () => {
  const manifest = JSON.parse(readFileSync(join(feature, 'UPSTREAM.json'), 'utf8'));
  assert.equal(manifest.license, 'Zlib');
  assert.equal(manifest.modifications.length, 0);
  for (const row of manifest.files) {
    const bytes = readFileSync(join(feature, 'vendor/recastnavigation', row.path));
    assert.equal(bytes.length, row.bytes, row.path);
    assert.equal(createHash('sha256').update(bytes).digest('hex'), row.sha256, row.path);
  }
});
