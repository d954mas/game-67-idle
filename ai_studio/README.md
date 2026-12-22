# AI Studio

The root command is a routing-only verification facade; domain behavior stays
in the owning Taskboard, asset, workspace, feature, and template tools:

```powershell
node ai_studio/studio.mjs describe --json
node ai_studio/studio.mjs verify --changed
node ai_studio/studio.mjs verify --domain assets
node ai_studio/studio.mjs verify --full
```

`verify --changed` reads NUL-delimited Git porcelain and selects only shared
owner domains. Unknown shared paths fail ownership instead of silently running
everything. It never discovers or executes `games/<id>`; the root
`games/new_game.mjs` workflow is the exact exception. `verify --domain <id>`
runs one owner explicitly. Both keep to the everyday checks: the `core` tier of
the native tests, and the Blender tool tests only while files under
`ai_studio/assets/tools/blender/` are uncommitted. `--release` adds the rest: the
`slow` native tier, the network integration build, and the web, package and
platform proof. CI always passes it; pass it yourself after changing
`features/network-core`, `online-room` or `body-sync`. `verify --full` runs up to
three owner domains in parallel with `--release` on. Checks inside one domain remain
ordered. Blocked/setup exits `2`, executed failures exit `1`, and passes exit
`0`.

Runs queue per machine, across sessions and worktrees: a second `verify` prints
which run it waits for and starts when that run ends or dies, or after 20
minutes. Overlapping runs oversubscribe the CPU and fail on timeouts. Add
`--no-wait` to start anyway. To verify several domains, pass them to one run:
`--domain assets,features`.

## Fast local feedback

During ordinary game edits, use the game's documented native build/run path and
run tests for the changed contract. Some games already expose a native `dev`
loop; others retain a web-oriented `build/run` CLI. Check the selected game's
`README.md` before choosing a command. The shared `iterate.py` is a proof loop for
the independent feature consumer, not a universal game launcher.

In a game root, `node tools/game.mjs test --only <ctest-name>` selects a native
test. The current starter and shared consumer skip unrelated Node suites in
that mode; older game copies may still run them. Regular `test` retains the
core and tooling checks. Current measurements and compatibility limits are in
the [iteration performance research](workspace/iteration_performance_research.md).

For browser-specific changes or web validation, the Studio root can route a
preview through the catalog-selected game's own build tooling:

```powershell
node ai_studio/runtime_automation/preview_game.mjs --game <game-id> --preset wasm-devapi-debug
```

The adapter skips source-proof hashing and marks its output as non-proof.
The current starter also supports the `--preview` flag on its own web builder.
Preview artifacts cannot be packaged as a release.
Native capture and release verification still require their full freshness
evidence. See [Runtime Automation](runtime_automation/README.md#fast-web-preview).

The Studio-wide `verify --full` is the complete CI/acceptance gate. It is not the
inner game iteration loop. `verify --changed` selects whole affected owner
domains and can include expensive repository lifecycle fixtures; use the owning
module's focused tests while editing, then run that owner before integration.

`ai_studio/` is the target home for reviewed AI game-studio pipeline modules.
Do not use it as a dump: move a module here only after it has an owner, contract,
public surface, internals, and validation path.

## Current Shape

- `config.mjs`: neutral loader for committed Studio defaults plus the ignored
  local override; key, environment, default, and path interpretation stays in
  the owning module.
- `tree.json`: declarative source for the working architecture tree.
- `studio_shell/`: one browser entry point, shared collapsible left navigation,
  theme, and unified local server for AI Studio surfaces.
- `architecture_map/`: live architecture map renderer and validation report for
  unmapped files.
- `assets/`: reviewed asset-facing modules, starting with Asset Viewer.
- `workspace/`: local/private workspace mounts, privacy preflight, and paired
  Studio/game worktrees for parallel feature agents.
- `runtime_automation/`: reviewed local DevAPI, capture, screenshot health, and
  UI readability proof helpers.
- `core_harness/`: reviewed core routing and agent harness docs.
- `core_harness/workflow/orchestration/`: reviewed bounded orchestration rule.
- `core_harness/agent_surfaces/`: generated Codex/Claude compatibility surfaces.
- `core_harness/profiling/`: passive hook diagnostics, canonical Codex session
  status, and chat-session reflection ownership.
- `dev_environment/`: local developer-environment generators such as VS Code
  task and launch file generation.
- `shaders/`: shader writing rules and checker, offline shader preparation, reference linking, and optional vendor profiling.
- `feature_testing/`: independent shared-feature test consumer, separate from
  the blank game starter.
- `taskboard/`: reviewed durable task state module.

Create domain folders such as `assets/` or `tech/` only when that module is
reviewed and ready to move.

## Task Routing

Load only the route that matches the current task:

- Repository contract and hard invariants: `AGENTS.md`.
- Current game context: `games/<game-id>/`.
- New game folder creation:
  `node games/new_game.mjs --id <game-id> --visibility public|private --require-visibility`.
- VS Code task/launch regeneration:
  `node ai_studio/dev_environment/vscode_projects.mjs`.
- Private/local game mounts and leak preflight:
  `ai_studio/workspace/README.md` and
  `node ai_studio/workspace/games.mjs preflight --json`.
- Agent shell hooks are generated from
  `ai_studio/core_harness/agent_surfaces/hooks_sync.mjs`; private game creation
  installs the parent repository's pre-commit privacy preflight.
- Agent workflow, context policy, Markdown shape, or multi-agent use:
  `ai_studio/core_harness/workflow/README.md`.
- Independent bounded work where delegation reduces latency, context, or risk:
  `ai_studio/core_harness/workflow/orchestration/README.md`.
- Core entrypoint/doc references:
  `node ai_studio/core_harness/validation/doc_reference_check.mjs`.
- Generated Codex/Claude skills and hook surfaces:
  `node ai_studio/core_harness/agent_surfaces/sync.mjs --check`.
- Profiling, prototype closeout, or visual/asset routing:
  `ai_studio/core_harness/profiling/README.md`.
- Durable task state and task commands: `ai_studio/taskboard/README.md` and
  `node ai_studio/taskboard/cli.mjs context --json`.
- Runtime evidence, DevAPI client, screenshots, pixel health, and UI
  readability proof: `ai_studio/runtime_automation/README.md`.
- Reusable schema-first game-state feature:
  `features/game-state/README.md`.
- AI Studio architecture and refactor tree: `ai_studio/tree.json` and
  `ai_studio/architecture_map/README.md`.
- AI Studio browser entry point:
  `powershell.exe -NoProfile -ExecutionPolicy Bypass -File ai_studio/studio_shell/start_site_windows.ps1 -Restart -Open`.
- Asset browsing and review:
  `http://127.0.0.1:8765/asset_viewer/`.
- Blender modeling helpers and model checks:
  `ai_studio/assets/tools/blender/README.md`.
- Image generation, cutouts, region detection and slicing:
  `ai_studio/assets/tools/image/README.md`.
- Architecture map validation report:
  `node ai_studio/architecture_map/validate_map.mjs`.

Detailed procedures belong in owned modules, docs, or skills, not here.

## Operating Rules

- Make one scoped change, then run the narrowest command that proves it.
- Do not call a slice done from one green gate; use the validation reference for
  acceptance rules.
- If the lead says a game/prototype is done, stopped, or only a test, stop game
  implementation and follow task/status instructions.

## Map Ownership

`ai_studio/tree.json` is the single architecture source. The
[architecture map guide](architecture_map/README.md) owns coverage,
validation and UI details. Run
`node ai_studio/architecture_map/validate_map.mjs` after changing ownership.

## Module Intake Rule

Move a module here only with: owner, README/contract, public surface, internal
helpers, and validation or an explicit no-validator reason.

## Review Loop

1. Pick one module from the map.
2. Decide: move to `ai_studio/`, keep external, or delete.
3. Create/update the module README after the decision.
4. Move reviewed source files and update callers.
5. Refresh the map validation report and run focused validators.
