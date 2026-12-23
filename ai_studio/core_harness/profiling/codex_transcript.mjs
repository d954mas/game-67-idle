import { closeSync, existsSync, openSync, readSync, readdirSync, statSync } from "node:fs";
import { homedir } from "node:os";
import { basename, join, resolve } from "node:path";
import { StringDecoder } from "node:string_decoder";

function sessionRoot() {
  return process.env.CODEX_SESSION_ROOT || join(homedir(), ".codex", "sessions");
}

function transcriptCandidates(root) {
  if (!existsSync(root)) return [];
  const files = [];
  const pending = [root];
  while (pending.length > 0) {
    const dir = pending.pop();
    for (const entry of readdirSync(dir, { withFileTypes: true })) {
      const path = join(dir, entry.name);
      if (entry.isDirectory()) pending.push(path);
      else if (entry.isFile() && entry.name.endsWith(".jsonl")) files.push(path);
    }
  }
  return files;
}

export function resolveCodexTranscript({ transcript = "", sessionId = "" } = {}) {
  if (transcript) return resolve(transcript);
  const explicit = process.env.CODEX_SESSION_FILE || "";
  if (explicit && existsSync(explicit)) return resolve(explicit);

  const wanted = sessionId || process.env.CODEX_THREAD_ID || "";
  const files = transcriptCandidates(sessionRoot());
  if (wanted) {
    const exact = files.find((path) => basename(path).includes(wanted));
    if (exact) return exact;
    const short = wanted.slice(0, 8);
    const partial = files.find((path) => basename(path).includes(short));
    if (partial) return partial;
  }
  return files.sort((a, b) => statSync(b).mtimeMs - statSync(a).mtimeMs)[0] || "";
}

function outputText(value) {
  if (value === undefined || value === null) return "";
  if (typeof value === "string") return value;
  if (Array.isArray(value)) return value.map(outputText).filter(Boolean).join("\n");
  if (typeof value === "object") {
    return [value.text, value.output, value.stdout, value.stderr, value.message, value.error]
      .map(outputText)
      .filter(Boolean)
      .join("\n");
  }
  return String(value);
}

function parseArguments(raw) {
  try { return JSON.parse(String(raw || "{}")); } catch { return {}; }
}

export function embeddedCommands(input) {
  const source = String(input || "");
  const commands = [];
  // The exec wrapper spells the shell string `command` or `cmd` depending on the
  // tool it calls; missing the second spelling hides most work behind the batch.
  for (const quoted of source.matchAll(/["']?(?:command|cmd)["']?\s*:\s*("(?:\\.|[^"\\])*")/gs)) {
    try { commands.push(JSON.parse(quoted[1])); } catch { /* try other forms */ }
  }
  for (const single of source.matchAll(/["']?(?:command|cmd)["']?\s*:\s*'((?:\\.|[^'\\])*)'/gs)) {
    commands.push(single[1].replace(/\\'/g, "'").replace(/\\\\/g, "\\"));
  }
  for (const template of source.matchAll(/["']?(?:command|cmd)["']?\s*:\s*(?:String\.raw)?`((?:\\.|[^`\\])*)`/gs)) commands.push(template[1]);
  // A session stores a helper once and then calls it with the command alone: eval(load("run"))(`...`).
  for (const call of source.matchAll(/load\([^()]*\)\)\s*\(\s*(?:String\.raw)?(?:"((?:\\.|[^"\\])*)"|'((?:\\.|[^'\\])*)'|`((?:\\.|[^`\\])*)`)/gs)) {
    commands.push((call[1] ?? call[2] ?? call[3]).replace(/\\n/g, "\n").replace(/\\(["'`\\])/g, "$1"));
  }
  return commands.filter((command) => String(command).trim());
}

// What an exec cell without a shell command did: the host tools it called, or only defining a helper.
function cellWork(input) {
  const source = String(input || "");
  const tools = [...new Set([...source.matchAll(/\btools\.(\w+)/g)].map((match) => match[1]))].filter((tool) => tool !== "exec_command");
  if (tools.length) return tools.map((tool) => `tools.${tool}`).join(" ");
  // A helper the session wrote for itself; what it runs is in an earlier cell.
  return /\bload\(/.test(source) ? "own helper" : "functions.exec";
}

function commandFor(payload) {
  const name = String(payload.name || "tool");
  if (payload.type === "function_call") {
    const args = parseArguments(payload.arguments);
    if (/^(?:shell_command|exec_command|bash|shell)$/i.test(name)) {
      return String(args.command || args.cmd || name).trim();
    }
    return name;
  }
  if (name === "exec") {
    // Defining a helper runs nothing, whatever command its body spells.
    if (/^\s*store\(/.test(payload.input) && !/\bawait\s+eval\(\s*load\(/.test(payload.input)) return "store helper";
    const commands = embeddedCommands(payload.input);
    if (commands.length === 1) return commands[0];
    if (commands.length > 1) return `functions.exec (${commands.length} nested calls)`;
    return cellWork(payload.input);
  }
  return name;
}

export function categoryFor(command, tool) {
  const text = `${command} ${tool}`.toLowerCase();
  if (/spawn_agent|followup_task|send_message|wait_agent/.test(text)) return "delegation";
  if (/node --test|pytest|unittest|\bverify\b|\btest\b/.test(text)) return "validation";
  if (/git (?:commit|add|push|status|log|diff)/.test(text)) return "task_status";
  if (/apply_patch|cmake|ninja|\bbuild\b/.test(text)) return "implementation";
  if (/\bblender\b|ffmpeg|ffprobe|render_|\brender\b/.test(text)) return "render";
  if (/imagegen|image_gen|generate\.py/.test(text)) return "image generation";
  if (/codex(?:\.exe)? exec|\bagy\b|\bclaude -p\b/.test(text)) return "other agents";
  if (/devapi|screenshot|capture|\bgame\.exe|chrome|serve_web|cua_repl|view_image/.test(text)) return "running the game";
  if (/askuserquestion|exitplanmode|start-sleep|\bsleep \d|wait-process|tools\.write_stdin|^wait\b/.test(text)) return "waiting";
  if (/web__|websearch|webfetch|https?:\/\//.test(text)) return "web";
  if (/\brg\b|grep|find|select-string|get-content|get-childitem|read_mcp|\b(?:cat|ls|head|tail|sed|dir|type) |\bgit (?:-c \S+ |-C \S+ )*(?:show|blame|ls-files|cat-file)/.test(text)) return "research";
  if (/\bpython(?:3|\.exe)?\b|python_run|\bpy -|\bnode(?:\.exe)? |\bnpm\b/.test(text)) return "scripts";
  return "tooling";
}

// Reading a few lines never explains a slow command line; the program beside it does.
const QUICK = /^(?:cat|sed|head|tail|ls|dir|wc|grep|rg|sort|uniq|cut|tr|awk|mkdir|cp|mv|rm|touch|test|\[|date|sleep|start-sleep|select-\S+|get-\S+|format-\S+|out-\S+|git (?:-\S+ \S+ )*(?:status|log|diff|show|add|rev-parse|ls-files))\b/i;

// The program a command line really spends its time in: setup such as cd and variable assignments is skipped.
export function programOf(command) {
  const parts = String(command || "").replace(/@'[\s\S]*?'@|<<\s*'?(\w+)'?[\s\S]*?\n\1/g, " ").split(/&&|\|\||[;\n|]/).map((part) => part.trim());
  const setup = /^(?:cd|set-location|pushd|export|set|\$[\w:]+\s*=|[\w]+=|#|echo|write-output|function|if|then|fi|do|done|for|foreach|while|\}|\{|$)/i;
  const work = parts.filter((part) => part && !setup.test(part));
  const main = work.find((part) => !QUICK.test(part)) || work[0] || parts.find(Boolean) || "";
  const words = main.replace(/^&\s*/, "").replace(/^(?:timeout|time|nohup)\s+(?:\d+\S*\s+)?/, "").split(/\s+/);
  const name = (word) => String(word || "").replace(/["'`]/g, "").split(/[\\/]/).at(-1);
  const program = name(words[0]).replace(/\.exe$/i, "");
  if (/^git$/i.test(program)) {
    const at = words.findIndex((word, index) => index > 0 && !word.startsWith("-") && !/^-[cC]$/.test(words[index - 1]));
    return `git ${words[at] || ""}`.trim();
  }
  if (/^(?:node|python\d?|py|cmake|ctest|gh|npm|powershell|pwsh|bash)$/i.test(program)) {
    const scripts = words.slice(1).map(name).filter((word) => /\.(?:mjs|js|py|ps1|sh)$/i.test(word));
    if (scripts.length) {
      const script = scripts.find((word) => word !== "python_run.mjs") || scripts[0];
      const verb = words[words.findIndex((word) => name(word) === script) + 1] || "";
      return `${script}${/^[a-z][\w-]*$/i.test(verb) ? ` ${verb}` : ""}`;
    }
    return `${program} ${words[1] || ""}`.trim().slice(0, 40);
  }
  // Pieces of an inline script are not programs.
  return /^[\w.:+-]{2,40}$/.test(program) && !/^\d+$/.test(program) ? program : "inline script";
}

// Sessions store helpers of their own (`store("py", ...)`) and call them by name, so the program stands in an earlier cell.
function rememberHelpers(input, helpers) {
  for (const stored of String(input || "").matchAll(/\bstore\(\s*["'`]([^"'`]*)["'`]\s*,([\s\S]*?)(?=\bstore\(|$)/g)) helpers.set(stored[1], stored[2].slice(0, 4000));
}

function helperText(input, helpers, depth = 0) {
  if (depth > 3) return "";
  return [...String(input || "").matchAll(/\bload\(\s*["'`]([^"'`]*)["'`]\s*\)/g)]
    .map((match) => helpers.get(match[1]) || "")
    .map((body) => `${body}\n${helperText(body, helpers, depth + 1)}`).join("\n");
}

// One call often edits, builds and looks at the result; it is named after the heaviest part. Heaviest first.
const HEAVY_WORK = [
  [/\bblender(?:\.exe)?["']? |--background --python/i, "blender", "render"],
  [/capture\w*\.(?:mjs|py)|devapi|screenshot|\bsnap\(|record_\w+\.py|--play\b|game\.exe|_client\.exe/i, "build and look", "running the game"],
  [/game\.mjs["']? test|node --test|\bctest\b|studio\.mjs verify|unittest/i, "tests", "validation"],
  [/game\.mjs["']? (?:native|build|run|playable|package)|cmake --build|\bninja\b|build_web/i, "build", "implementation"],
  [/ffmpeg/i, "ffmpeg", "render"],
  [/start-sleep|\bsleep \d|\buntil \[|\btools\.write_stdin/i, "waiting for a command", "waiting"],
  [/\btools\.apply_patch|set-content|out-file|writefile|write_text|\.write\(/i, "edit files", "implementation"],
  [/\btools\.view_image|\bimage\(/i, "tools.view_image", "running the game"],
  [/python|\bpy -/i, "python -", "scripts"],
];
const UNNAMED = new Set(["inline script", "several at once", "own helper", "python -", "tools.write_stdin"]);

// Names a call that its first program does not explain, from everything the call and its helpers contain.
export function heaviestWork(program, text) {
  const heavy = UNNAMED.has(program) && HEAVY_WORK.find(([pattern]) => pattern.test(text));
  return heavy ? { program: heavy[1], category: heavy[2] } : null;
}

function outputMetrics(text) {
  if (!text) return {};
  // The host reports what it cut; those tokens were produced and paid for even
  // though the model never saw them, so they belong in the cost, not the loss.
  const truncated = text.match(/original token count:\s*(\d+)/i);
  const metrics = { output_chars: text.length, output_lines: text.split(/\r?\n/).length };
  if (truncated) metrics.output_truncated_tokens = Number(truncated[1]);
  return metrics;
}

function failedOutput(text, command = "") {
  const exitCodes = [...text.matchAll(/^Exit code:\s*(-?\d+)/gm)].map((match) => Number(match[1]));
  if (/^(?:rg|grep|egrep|fgrep|findstr|ack|select-string)(?:\s|$)/i.test(command.trim())
    && exitCodes.length > 0
    && exitCodes.every((code) => code === 1)) return false;
  if (/^Script failed\b/m.test(text)) return true;
  if (/^Script completed\b/m.test(text)) return false;
  return exitCodes.length > 0 ? exitCodes.some((code) => code !== 0) : false;
}

function tokenTelemetry(payload, measuredRecords) {
  const totals = payload?.info?.total_token_usage;
  if (!totals) return null;
  const currentContext = Number(payload?.info?.last_token_usage?.total_tokens || 0);
  const contextWindow = Number(payload?.info?.model_context_window || 0);
  return {
    available: true,
    measured_records: measuredRecords,
    input_tokens: Number(totals.input_tokens || 0),
    cached_input_tokens: Number(totals.cached_input_tokens || 0),
    output_tokens: Number(totals.output_tokens || 0),
    reasoning_output_tokens: Number(totals.reasoning_output_tokens || 0),
    total_tokens: Number(totals.total_tokens || 0),
    current_context_tokens: currentContext,
    model_context_window: contextWindow,
    context_utilization: contextWindow > 0 ? currentContext / contextWindow : null,
  };
}

export function* transcriptLines(file) {
  const descriptor = openSync(file, "r");
  try {
    const buffer = Buffer.alloc(64 * 1024);
    const decoder = new StringDecoder("utf8");
    let pending = "", index = 0;
    for (;;) {
      const bytes = readSync(descriptor, buffer, 0, buffer.length, null);
      if (bytes === 0) break;
      const text = decoder.write(buffer.subarray(0, bytes));
      let start = 0;
      for (let end = text.indexOf("\n"); end !== -1; end = text.indexOf("\n", start)) {
        const line = pending + text.slice(start, end);
        yield [index++, line.endsWith("\r") ? line.slice(0, -1) : line];
        pending = "";
        start = end + 1;
      }
      pending += text.slice(start);
    }
    yield [index, pending + decoder.end()];
  } finally {
    closeSync(descriptor);
  }
}

export function readCodexSessionCwd(file) {
  try {
    for (const [, text] of transcriptLines(file)) {
      const meta = JSON.parse(text);
      return meta.type === "session_meta" ? String(meta.payload?.cwd || "") : "";
    }
  } catch { return ""; }
  return "";
}

export function parseCodexTranscript(file) {
  if (!file || !existsSync(file)) {
    return {
      records: [], turns: [], errors: [], exists: false, sourceKind: "codex-transcript",
      tokenTelemetry: { available: false, measured_records: 0 },
      durationTelemetry: { available: false, start_records: 0, result_records: 0, measured_records: 0 },
    };
  }

  const records = [];
  const turns = [];
  let turnStart = 0, turnTools = 0, lastActivity = 0;
  const errors = [];
  const helpers = new Map();
  const pending = new Map();
  const runningCells = new Map();
  let sessionId = "";
  let tokenRecords = 0;
  let tokens = { available: false, measured_records: 0 };

  for (const [index, rawLine] of transcriptLines(file)) {
    if (!rawLine.trim()) continue;
    let line;
    try { line = JSON.parse(rawLine); } catch (error) {
      errors.push(`line ${index + 1}: invalid JSON: ${error.message}`);
      continue;
    }
    const payload = line.payload || {};
    if (line.type === "response_item") {
      const ts = line.timestamp ? Date.parse(line.timestamp) : 0;
      if (payload.type === "message" && payload.role === "user") {
        if (turnStart && lastActivity > turnStart) turns.push({ ms: lastActivity - turnStart, tools: turnTools });
        turnStart = ts;
        turnTools = 0;
        lastActivity = ts;
      } else if (payload.type === "custom_tool_call" || payload.type === "function_call") {
        turnTools += 1;
        lastActivity = ts || lastActivity;
      } else if (payload.type === "custom_tool_call_output" || payload.type === "function_call_output") {
        lastActivity = ts || lastActivity;
      }
    }
    if (line.type === "session_meta") {
      sessionId = String(payload.id || sessionId);
      records.push({
        ts: line.timestamp || "", phase: "session", category: "context",
        intent: "session start (codex)", result: "pass", value: "unknown",
        event_type: "session_start", tools: ["codex/session"], commands: [],
        session_id: sessionId, source_session_file: file, __line: index + 1,
      });
      continue;
    }
    if (line.type === "event_msg" && payload.type === "token_count") {
      tokenRecords += 1;
      tokens = tokenTelemetry(payload, tokenRecords) || tokens;
      continue;
    }
    if (line.type !== "response_item") continue;
    if (payload.type === "custom_tool_call" || payload.type === "function_call") {
      const callId = String(payload.call_id || payload.id || "");
      if (!callId) continue;
      pending.set(callId, { ts: line.timestamp || "", payload, line: index + 1 });
      continue;
    }
    if (payload.type !== "custom_tool_call_output" && payload.type !== "function_call_output") continue;
    const callId = String(payload.call_id || "");
    const start = pending.get(callId);
    if (!start) continue;
    pending.delete(callId);
    const endTs = line.timestamp || "";
    const durationMs = Date.parse(endTs) - Date.parse(start.ts);
    const text = outputText(payload.output);
    const tool = String(start.payload.name || "tool");
    const fullCommand = commandFor(start.payload);
    let program = programOf(fullCommand);
    let category = categoryFor(fullCommand, tool);
    if (tool === "exec") {
      if (fullCommand === "own helper" || fullCommand === "store helper") program = fullCommand;
      // A helper that takes one bare word gets the name of a take, not a command.
      else if (/\bload\(/.test(start.payload.input) && /^[\w.-]+$/.test(fullCommand.trim())) program = "own helper";
      else if (/nested calls\)$/.test(fullCommand)) program = "several at once";
      if (program !== "store helper") {
        const work = heaviestWork(program, `${start.payload.input}\n${helperText(start.payload.input, helpers)}`);
        if (work) ({ program, category } = work);
      }
      rememberHelpers(start.payload.input, helpers);
    }
    const command = fullCommand.slice(0, 500);
    const failed = failedOutput(text, command);
    const waitCell = tool === "wait"
      ? String(parseArguments(start.payload.arguments).cell_id || "")
      : "";
    if (waitCell && runningCells.has(waitCell)) {
      const original = runningCells.get(waitCell);
      const totalDuration = Date.parse(endTs) - Date.parse(original.__start_ts);
      if (Number.isFinite(totalDuration) && totalDuration >= 0) original.duration_ms = totalDuration;
      // The agent works on while a cell runs; only the calls that wait for it hold the agent up.
      if (Number.isFinite(durationMs) && durationMs >= 0) original.blocked_ms = (original.blocked_ms || 0) + durationMs;
      const metrics = outputMetrics(text);
      original.output_chars = Number(original.output_chars || 0) + Number(metrics.output_chars || 0);
      original.output_lines = Number(original.output_lines || 0) + Number(metrics.output_lines || 0);
      original.ts = endTs;
      original.__line = index + 1;
      if (/automatic permission approval review did not finish before its deadline/i.test(text)) {
        original.category = "coordination";
        original.intent = "auto:approval-review";
        original.result = "blocked";
        original.value = "necessary_overhead";
        original.tools = ["codex/approval-review"];
        original.commands = [`approval review for: ${original.commands[0]}`.slice(0, 500)];
        original.failure_kind = "approval_timeout";
        runningCells.delete(waitCell);
        continue;
      }
      if (!/^Script running with cell ID\b/m.test(text)) {
        original.result = failed ? "fail" : "pass";
        original.value = failed ? "rework" : "unknown";
        runningCells.delete(waitCell);
      }
      continue;
    }
    const nested = tool === "exec" ? embeddedCommands(start.payload.input) : [];
    const record = {
      ts: endTs, phase: "session", category, program,
      intent: `auto:${tool}`, result: failed ? "fail" : "pass",
      value: failed ? "rework" : "unknown", event_type: "tool_call_result",
      tools: [`codex/${tool}`], commands: [command], session_id: sessionId,
      source_call_id: callId, source_session_file: file, __line: index + 1,
      __start_ts: start.ts,
      ...outputMetrics(text),
    };
    // A parallel batch hides several commands behind one timing and one output.
    // Keep the nested list so a report can classify the batch without pretending
    // the shared bytes belong to any single command inside it.
    if (nested.length > 1) {
      record.nested_commands = nested.slice(0, 20).map((entry) => String(entry).slice(0, 200));
      const programs = new Set(nested.map(programOf));
      if (program === "several at once" && programs.size === 1) record.program = [...programs][0];
      record.named = program !== "several at once";
    }
    if (tool === "spawn_agent") record.subagent_type = String(parseArguments(start.payload.arguments).task_name || "agent");
    if (Number.isFinite(durationMs) && durationMs >= 0) {
      record.duration_ms = durationMs;
    }
    const runningCell = text.match(/^Script running with cell ID\s+(\S+)/m);
    if (runningCell) {
      record.result = "unknown";
      record.value = "necessary_overhead";
      record.blocked_ms = record.duration_ms || 0;
      runningCells.set(runningCell[1], record);
    }
    records.push(record);
  }

  if (turnStart && lastActivity > turnStart) turns.push({ ms: lastActivity - turnStart, tools: turnTools });
  const resultRecords = records.filter((record) => record.event_type === "tool_call_result").length;
  const measuredRecords = records.filter((record) => record.event_type === "tool_call_result"
    && Number.isFinite(Number(record.duration_ms))).length;

  return {
    records,
    turns,
    errors,
    exists: true,
    sourceKind: "codex-transcript",
    tokenTelemetry: tokens,
    durationTelemetry: {
      available: measuredRecords > 0,
      start_records: resultRecords,
      result_records: resultRecords,
      measured_records: measuredRecords,
    },
  };
}
