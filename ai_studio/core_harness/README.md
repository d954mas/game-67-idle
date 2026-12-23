# Core Harness

What the agent hosts need around the repository rules in `AGENTS.md`.

- [agent_surfaces](agent_surfaces/README.md): one source of skills and hooks for
  Codex and Claude, and [how to write a skill](agent_surfaces/skill_authoring.md).
- [profiling](profiling/README.md): what agent sessions spend their time on.
- `validation/`: `doc_reference_check.mjs` finds Markdown that names files that no longer
  exist, but only in `AGENTS.md`, `CLAUDE.md`, `ai_studio/README.md` and this folder. `verify_queue.mjs` keeps
  `studio.mjs verify` to one run at a time per machine.
- [tool_lib](tool_lib/README.md): small helpers shared by Studio tools.

## Enforcement boundary

These checks are mechanical:

- CI runs `studio.mjs verify --release` over every domain on pull requests and on
  master.
- For Markdown changes CI runs `agent_surfaces/sync.mjs --check`,
  `doc_reference_check.mjs` and `validate_map.mjs --strict` instead.
- `ai_studio/taskboard/store.mjs` refuses to close a task without evidence.
- The game CLI refuses release code that is not optimized for speed
  (`ai_studio/game_tools/README.md#release-optimization-gate`).
- A pre-commit hook runs the private-game privacy check
  (`ai_studio/workspace/README.md`).

Everything else is advice, and the lead is the backstop.

Pin the engine submodule only to reviewed commits from the engine's `master`.
