# Core Harness Profiling

Profiling records and reviews agent harness behavior. It is part of Core
Harness because it observes the agent loop itself: session starts, shell command
starts/results, failures, repeated commands, slow commands, coverage gaps, and
subagent transcript diagnostics.

Lightweight hook profiles require matching start events or an explicit
`duration_ms`; some hosts record results only. A complete Codex review reads the
canonical rollout transcript directly, including tool timing and token totals.
The Codex parser reads UTF-8 in 64 KiB chunks so a long transcript does not
require one whole-file JavaScript string. Memory still includes the retained
records and one JSON line; an individual record must fit the JSON parser.

Profiling is passive. Hooks write JSONL records under `tmp/session_profiles/`.
Those files are disposable live diagnostics, not the source of truth. Codex
rollout transcripts remain in the user-local Codex session store, so cleaning
`tmp/` cannot erase the evidence. Generated reports are local and uncommitted.

Reports distinguish observed hook/session records from advisory diagnosis.
They do not prove process conventions or select models.

Stay local-first for AI observability. Do not add external tracing, eval, or
dashboard services unless a concrete repeated need exists, such as shared human
review, comparable datasets/evals, production telemetry, OTLP integration, or a
local JSONL workflow that cannot answer an important repeated question.

## Transcript Cost

Every tool result is re-read on every later request, so output volume is a
recurring charge, not a one-off. A host caps what the model sees, not what a
command produces: in one measured week 59M Codex tokens were generated and cut
before anyone read them.

The bytes come from the shell, not from studio commands -- of 196 MB in that
week, taskboard, `game.mjs`, devapi and the rest of the studio produced 21 MB
together. Three habits carry the remainder:

- Do not walk a tree by naming it. `rg --files tmp` lists 70k files even though
  `tmp/` is ignored, because an explicit path overrides ignore rules. Search
  with a glob and a limit, or list with `git ls-files <dir> | head -50`.
- Read every place you know you need in one call, each function whole, but not a
  large file whole. Reading in slices costs more than it saves: in the three
  largest Codex sessions of one week a typical read returned 500-800 tokens, each
  step re-read a conversation of some 140k, and 47% of the reads went back to a
  file read within the last ten steps.
- Build through `tools/game.mjs`, which keeps compiler chatter out of the
  transcript. Raw `cmake --build` put 30 MB into it in that same week.

Waiting costs steps as well: in those sessions 738 of 2041 waits found the command
still running, mostly after one second of patience.

Keep binaries out of the transcript, patch through the harness edit tool rather
than shell-escaped strings, and when a result comes back truncated, narrow the
query instead of re-running it wider.

`iteration_report.mjs` reports what this costs per week.

## Boundary

- `agent_surfaces/` owns generated hook config for Codex and Claude.
- `profiling/` owns the recorder commands that those hooks run.
- Taskboard store/domain code does not know about session profiling.

## Commands

Review a week of work across every session:

```powershell
node ai_studio/core_harness/profiling/iteration_report.mjs --since 7d
node ai_studio/core_harness/profiling/iteration_report.mjs --since 14d --json
```

`iteration_report.mjs` answers what one session cannot: whether iteration is
getting cheaper, and which category is paying. It reads Claude transcripts and
Codex rollouts whose working directory is this repository, and reports per
harness the call count, measured command time, output volume, failure share,
median turn length and tools per turn; then the same by category, the noisiest
commands by output, and test-versus-source lines written in the window.

`where the time went` names the program behind every call. A call that edits,
builds and captures in one go counts as `build and look`; a Codex helper stored in
an earlier cell is named by what it runs. Claude calls sent together answer
together, so their shared time is charged once. A Codex command left running in a
cell counts only while the agent waits for it, not while it works on. The names come from text patterns:
trust the order of magnitude, not the last digit.

Output volume sits next to time on purpose: every tool result is re-read on each
later request, so a command that dumps a tree is charged again on every turn
that follows it. Truncated Codex output is reported as produced-and-cut tokens
rather than dropped, because that generation was paid for.

Parallel `functions.exec` batches keep one shared timing and one shared output.
The report classifies such a batch only when every nested command agrees, and
labels it `mixed batch` otherwise; nested commands appear in a counts-only list
because their shared bytes cannot be attributed honestly.

Review the active session:

```powershell
node ai_studio/core_harness/profiling/status.mjs
node ai_studio/core_harness/profiling/status.mjs --verbose
```

Review the complete current Codex session across date boundaries:

```powershell
node ai_studio/core_harness/profiling/status.mjs --complete --verbose
```

`--complete` reads Codex rollouts only; for another harness use `--verbose`.
In a session review, state which intervals the records do not cover and do not
fill them in from memory.

`--complete` resolves the rollout by `CODEX_THREAD_ID`; use
`--transcript <path>` only for an older or explicitly selected session.
It also reports a workflow advisory from session age, top-level tool-call count,
and the latest Codex context-window telemetry: checkpoint after four hours or
300 calls, and prefer a new session after six hours or 70% context use.
Command rollups keep `studio.mjs verify --changed`, `--domain`, and `--full`
separate so repeated release proof is visible without adding another runner.
Escalated approval-review time is reported as coordination time rather than as
execution time for the command that was waiting for approval.
The report names the noisiest single command as well as aggregate tool output,
so broad reads can be replaced with scoped queries.
Parallel `functions.exec` batches stay labeled as composite calls because their
shared timing and output cannot be attributed honestly to one nested command.

Show subagent transcript diagnostics:

```powershell
node ai_studio/core_harness/profiling/status.mjs --agents
```

Verify the single root Studio Python environment before Python-backed gates:

```powershell
node ai_studio/dev_environment/python_check.mjs
```

Create or repair that environment through `../../dev_environment/python_setup.mjs`;
its README owns the required Python 3.12 bootstrap command.

## Files

- `hook_record_fast.c` / `hook_record_fast.exe`: the single hook-recorder
  implementation. Windows hooks run the committed binary; other hosts no-op
  unless the binary is built explicitly with `build_hook_record_fast.mjs`.
- `codex_transcript.mjs`: canonical Codex rollout resolver and normalizer.
- `status.mjs`: lightweight or complete session report renderer.
- `agent_rollup.mjs`: optional subagent transcript rollup.
- `profile_lib.mjs`: session-log readers and CLI argument helpers.
- `tests/profiling.test.mjs`: focused profiling tests.
