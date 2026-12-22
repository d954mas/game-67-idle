import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import test from "node:test";

import { describeStudio } from "./studio.mjs";

const workflow = readFileSync(new URL("../.github/workflows/studio-verify.yml", import.meta.url), "utf8");

function eventBlock(name, nextMarker) {
  const start = workflow.indexOf(`  ${name}:`);
  assert.notEqual(start, -1, `missing ${name} event`);
  const end = workflow.indexOf(nextMarker, start);
  assert.notEqual(end, -1, `missing end marker for ${name} event`);
  return workflow.slice(start, end);
}

test("documentation-only and taskboard-state changes skip Studio CI without hiding executable surfaces", () => {
  const pullRequest = eventBlock("pull_request", "  push:");
  const push = eventBlock("push", "\n\npermissions:");
  for (const block of [pullRequest, push]) {
    assert.match(block, /paths-ignore:/);
    for (const path of [
      "ai_studio/taskboard/items/**",
      "**/*.md",
      ".claude/**/*.md",
      ".codex/skills/**/*.md",
    ]) {
      assert.ok(block.includes(`'${path}'`), `event block is missing ignored path ${path}`);
    }
  }
  assert.doesNotMatch(workflow, /^\s+- ['"]?\.claude\/\*\*['"]?\s*$/m);
  assert.doesNotMatch(workflow, /^\s+- ['"]?\.codex\/skills\/\*\*['"]?\s*$/m);
});

test("Studio CI is a Windows Ubuntu matrix with pinned current setup contracts", () => {
  assert.match(workflow, /matrix:\s*[\s\S]*os:\s*\[ubuntu-latest, windows-2022\]/);
  assert.match(workflow, /uses: actions\/checkout@v7/);
  assert.match(workflow, /submodules: recursive/);
  assert.match(workflow, /fetch-depth: 1/);
  assert.match(workflow, /uses: actions\/setup-node@v6/);
  assert.match(workflow, /node-version: ['"]24['"]/);
  assert.match(workflow, /package-manager-cache: false/);
  assert.match(workflow, /uses: actions\/setup-python@v6/);
  assert.match(workflow, /python-version: ['"]3\.12['"]/);
  assert.match(workflow, /cache: ['"]pip['"]/);
  assert.match(workflow, /cache-dependency-path: ai_studio\/python\/requirements\.direct\.txt/);
  assert.match(workflow, /python_setup\.mjs --base-python "\$pythonLocation\/bin\/python"/);
  assert.match(workflow, /python_setup\.mjs --base-python "\$env:pythonLocation\\python\.exe"/);
  assert.match(workflow, /name: Install native Linux dependencies/);
  assert.match(workflow, /apt-get install -y --no-install-recommends/);
  for (const packageName of [
    "libwayland-bin",
    "libwayland-dev",
    "wayland-protocols",
    "libxkbcommon-dev",
    "libxrandr-dev",
    "libxinerama-dev",
    "libxcursor-dev",
    "libxi-dev",
    "libgl1-mesa-dev",
    "xvfb",
  ]) {
    assert.match(workflow, new RegExp(`\\b${packageName}\\b`));
  }
  assert.match(workflow, /name: Prepare space-free CMake path \(Windows\)/);
  assert.match(workflow, /New-Item -ItemType Junction -Path \.toolchains\/cmake -Target \$cmakeRoot/);
  assert.doesNotMatch(workflow, /Copy-Item -Recurse/);
  assert.match(workflow, /GITHUB_PATH/);
  assert.match(workflow, /EMSDK_VERSION: ['"]7\.0\.0['"]/);
  assert.match(workflow, /uses: actions\/cache@v5/);
  assert.match(workflow, /id: emsdk-cache[\s\S]*path: \.toolchains\/emsdk[\s\S]*key: \$\{\{ runner\.os \}\}-emsdk-\$\{\{ env\.EMSDK_VERSION \}\}/);
  assert.match(workflow, /steps\.emsdk-cache\.outputs\.cache-hit != ['"]true['"]/);
  assert.match(workflow, /github\.com\/emscripten-core\/emsdk\.git/);
  assert.match(workflow, /emsdk install "\$EMSDK_VERSION"/);
  assert.match(workflow, /emsdk activate "\$EMSDK_VERSION"/);
  assert.match(workflow, /echo "EMSDK=\$EMSDK_PATH" >> "\$GITHUB_ENV"/);
  assert.doesNotMatch(workflow, /source\s+[^\n]*emsdk_env\.sh/);
  assert.match(workflow, /git -C external\/neotolis-engine rev-parse HEAD/);
  assert.match(workflow, /uses: hendrikmuhs\/ccache-action@v1\.2\.23/);
  assert.match(workflow, /hashFiles\(['"]templates\/template\/CMakeLists\.txt['"]\)/);
  assert.match(workflow, /-DCMAKE_C_COMPILER_LAUNCHER=ccache/);
  assert.match(workflow, /-DCMAKE_CXX_COMPILER_LAUNCHER=ccache/);
});

test("blocking verification runs every domain exactly once without advisory timing", () => {
  assert.match(workflow, /name: Blocking Studio verification[\s\S]*node ai_studio\/studio\.mjs verify --release --domain "\$\{\{ matrix\.group\.domains \}\}"/);
  const scheduled = [...workflow.matchAll(/^\s+- \{ name: [a-z-]+, domains: "([a-z,-]+)" \}\s*$/gm)]
    .flatMap((match) => match[1].split(","));
  assert.deepEqual([...scheduled].sort(), describeStudio().verification.domains.map((domain) => domain.id).sort());
  assert.doesNotMatch(workflow, /Build real reference-template wasm release|Assert wasm release artifact/);
  assert.doesNotMatch(workflow, /Advisory Canvas worker timing|AI_STUDIO_ASSERT_TIMING|worker_warm\.test\.mjs/);
  assert.doesNotMatch(workflow, /continue-on-error: true/);
});
