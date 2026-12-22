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

test("blocking verification runs every domain exactly once without advisory timing", () => {
  assert.match(workflow, /name: Blocking Studio verification[\s\S]*node ai_studio\/studio\.mjs verify --release --domain "\$\{\{ matrix\.group\.domains \}\}"/);
  const scheduled = [...workflow.matchAll(/^\s+- \{ name: [a-z-]+, domains: "([a-z,-]+)" \}\s*$/gm)]
    .flatMap((match) => match[1].split(","));
  assert.deepEqual([...scheduled].sort(), describeStudio().verification.domains.map((domain) => domain.id).sort());
  assert.doesNotMatch(workflow, /Build real reference-template wasm release|Assert wasm release artifact/);
  assert.doesNotMatch(workflow, /Advisory Canvas worker timing|AI_STUDIO_ASSERT_TIMING|worker_warm\.test\.mjs/);
  assert.doesNotMatch(workflow, /continue-on-error: true/);
});
