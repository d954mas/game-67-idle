import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import { syncBuiltinESMExports } from "node:module";
import { join } from "node:path";
import { tmpdir } from "node:os";
import { parseCodexTranscript, programOf } from "../codex_transcript.mjs";

function fixture(t, text) {
  const directory = fs.mkdtempSync(join(tmpdir(), "codex-lines-"));
  t.after(() => fs.rmSync(directory, { recursive: true, force: true }));
  const file = join(directory, "session.jsonl");
  fs.writeFileSync(file, text);
  return file;
}

function interceptReads(file, body, { chunkSize = 1, failAfter = Infinity } = {}) {
  const original = { openSync: fs.openSync, readSync: fs.readSync,
    readFileSync: fs.readFileSync, closeSync: fs.closeSync };
  let descriptor, reads = 0, closes = 0;
  fs.openSync = (...args) => {
    const opened = original.openSync(...args);
    if (args[0] === file) descriptor = opened;
    return opened;
  };
  fs.readFileSync = (...args) => {
    if (args[0] === file) {
      throw Object.assign(new RangeError("whole-file transcript string exceeds V8 limit"), { code: "ERR_STRING_TOO_LONG" });
    }
    return original.readFileSync(...args);
  };
  fs.readSync = (fd, buffer, offset, length, position) => {
    if (fd !== descriptor) return original.readSync(fd, buffer, offset, length, position);
    assert.ok(length <= 64 * 1024, "transcript reads must use a bounded buffer");
    if (reads++ >= failAfter) throw new Error("synthetic read failure");
    return original.readSync(fd, buffer, offset, Math.min(length, chunkSize), position);
  };
  fs.closeSync = (fd) => {
    if (fd === descriptor) closes += 1;
    return original.closeSync(fd);
  };
  syncBuiltinESMExports();
  try { return body(() => ({ reads, closes })); }
  finally { Object.assign(fs, original); syncBuiltinESMExports(); }
}

const meta = (id) => JSON.stringify({ type: "session_meta", payload: { id } });

test("Codex parsing streams split UTF8 and CRLF, retaining malformed and final-line numbers", (t) => {
  const output = "Exit code: 0\r\nПривет 🐈\r\nфинал";
  const file = fixture(t, [meta("ветка 🐈"), "", " \t", "{malformed",
    JSON.stringify({ type: "response_item", timestamp: "2026-10-16T00:00:00Z", payload: {
      type: "function_call", name: "exec_command", call_id: "call", arguments: JSON.stringify({ cmd: "echo Привет 🐈" }) } }),
    JSON.stringify({ type: "response_item", timestamp: "2026-10-16T00:00:01Z", payload: {
      type: "function_call_output", call_id: "call", output } }),
  ].join("\r\n"));
  interceptReads(file, (metrics) => {
    const result = parseCodexTranscript(file);
    assert.equal(typeof result.then, "undefined", "public parser remains synchronous");
    assert.equal(result.records.length, 2);
    assert.equal(result.records[0].session_id, "ветка 🐈");
    assert.equal(result.records[0].__line, 1);
    assert.equal(result.records[1].__line, 6);
    assert.deepEqual(result.records[1].commands, ["echo Привет 🐈"]);
    assert.equal(result.records[1].output_chars, output.length);
    assert.equal(result.records[1].output_lines, 3);
    assert.equal(result.records[1].duration_ms, 1000);
    assert.equal(result.errors.length, 1);
    assert.match(result.errors[0], /^line 4: invalid JSON:/);
    assert.ok(metrics().reads > 1);
    assert.equal(metrics().closes, 1);
  });
});

test("Codex parsing retains a record spanning full chunks and final newline semantics", (t) => {
  const id = "Я🐈".repeat(16000);
  const file = fixture(t, `${meta(id)}\r\n{broken}\r\n${meta("last")}\r\n`);
  interceptReads(file, (metrics) => {
    const result = parseCodexTranscript(file);
    assert.deepEqual(result.records.map((record) => [record.__line, record.session_id]), [[1, id], [3, "last"]]);
    assert.equal(result.errors.length, 1);
    assert.match(result.errors[0], /^line 2: invalid JSON:/);
    assert.ok(metrics().reads >= 3);
    assert.equal(metrics().closes, 1);
  }, { chunkSize: 64 * 1024 });
});

test("Codex streaming closes its descriptor when a chunk read fails", (t) => {
  const file = fixture(t, `${meta("session")}\n`);
  interceptReads(file, (metrics) => {
    assert.throws(() => parseCodexTranscript(file), /synthetic read failure/);
    assert.equal(metrics().closes, 1);
  }, { failAfter: 1 });
});

test("a command line is named by the program that does its work", () => {
  for (const [command, program] of [
    ["cd C:/repo; $env:X='1'; & 'C:/tools/cmake.exe' --build build", "cmake --build"],
    ["cat notes.md && node ai_studio/studio.mjs verify --changed | tail -3", "studio.mjs verify"],
    ["git -C games/private/demo status --short", "git status"],
    ["node ai_studio/dev_environment/python_run.mjs tools/render.py", "render.py"],
    ["rg -n shader src", "rg"],
    ["posE", "posE"],
    ["1920", "inline script"],
  ]) assert.equal(programOf(command), program, command);
});

test("calls through a stored helper are named by what the helper runs", (t) => {
  let n = 0;
  const call = (input) => {
    const id = `c${n += 1}`;
    return [
      { timestamp: `2026-08-10T10:0${n}:00.000Z`, type: "response_item", payload: { type: "custom_tool_call", call_id: id, name: "exec", input } },
      { timestamp: `2026-08-10T10:0${n}:20.000Z`, type: "response_item", payload: { type: "custom_tool_call_output", call_id: id, output: "Script completed" } },
    ];
  };
  const { records } = parseCodexTranscript(fixture(t, [
    { type: "session_meta", payload: { id: "s1" } },
    ...call('store("run", `async cmd=>text((await tools.exec_command({cmd:"Set-Location demo; "+cmd})).output)`)'),
    ...call('store("take", `async name=>eval(load("run"))("node tools/capture_study.mjs "+name)`)'),
    ...call('await eval(load("run"))(`rg -n shader src`)'),
    ...call('await eval(load("take"))("poseE")'),
    ...call('text(await tools.web__run({q:"x"}))'),
  ].map((line) => JSON.stringify(line)).join("\n")));
  assert.deepEqual(records.filter((record) => record.program).map((record) => [record.program, record.category]), [
    ["store helper", "tooling"], ["store helper", "tooling"], ["rg", "research"], ["build and look", "running the game"], ["tools.web__run", "web"],
  ]);
});

test("a command left running holds the agent up only while it is waited for", (t) => {
  const line = (time, payload) => JSON.stringify({ timestamp: `2026-08-10T10:${time}.000Z`, type: "response_item", payload });
  const { records } = parseCodexTranscript(fixture(t, [
    line("00:00", { type: "custom_tool_call", call_id: "a", name: "exec", input: 'await tools.exec_command({cmd:"node tools/game.mjs test"})' }),
    line("00:01", { type: "custom_tool_call_output", call_id: "a", output: "Script running with cell ID 7\n" }),
    line("05:00", { type: "function_call", call_id: "b", name: "wait", arguments: '{"cell_id":"7"}' }),
    line("05:02", { type: "function_call_output", call_id: "b", output: "Script completed\n" }),
  ].join("\n")));
  const [record] = records.filter((item) => item.program);
  assert.deepEqual([record.duration_ms, record.blocked_ms], [302_000, 3_000]);
});
