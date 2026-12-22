---
name: nt-chat-session-reflection
description: "Review an AI work session when the user requests a retrospective of failures, delays, context loss, tool use, or process improvements."
---

# NT Chat Session Reflection

Explain the requested session problems and the changes most likely to help.
Match the depth to the question: a specific delay does not require a full audit.

## Evidence

Prefer recorded events and artifacts to recollection. Select sources that answer
the question; follow links or inspect specific tasks only when needed.

- For a full Codex retrospective, run
  `node ai_studio/core_harness/profiling/status.mjs --complete --verbose`.
  It reads the canonical rollout by `CODEX_THREAD_ID`, including midnight
  crossings. Use `--transcript <path>` for another explicitly selected session.
- For a non-Codex harness, use
  `node ai_studio/core_harness/profiling/status.mjs --verbose` and report coverage.
- For a trend across sessions (iteration cost, noisiest commands), run
  `node ai_studio/core_harness/profiling/iteration_report.mjs --since 7d`.
- Inspect relevant task logs, validation output, diffs, screenshots, and
  conversation context to connect events to the resulting work.

## Review Shape

State the scope, inspected evidence and its gaps, actual result, and important
findings. Explain each material finding through its observed symptom, supported
cause, and a better approach. Prioritize concrete improvements by expected
benefit; include only those supported by the evidence.

For a full review, cover relevant tool/subagent use, context management,
planning, validation, and product quality. Distinguish product, pipeline, and
agent behavior problems where that helps assign the fix.

## Durable Changes

Do not edit files by default. If the user asks to preserve lessons, update the
owning `ai_studio/` module README or the focused reusable knowledge page,
depending on whether the lesson is workflow/tooling or game-development
knowledge. Update an existing lead-owned task when appropriate; propose new
work unless the lead explicitly requests item creation. A retrospective alone
does not authorize implementing its recommendations.

## Non-Negotiables

- Do not invent concrete examples.
- Mark weak evidence, broken profiling coverage, stale artifacts, and unknown
  intervals clearly.
- Do not infer time spent from memory when profiler coverage is broken; mark it
  `partial`, `likely`, or `unknown`.
- Do not mark the project goal complete from a retrospective.
- Keep raw telemetry and generated reflection artifacts in `tmp/session_profiles`
  unless the lead asks to preserve them.
