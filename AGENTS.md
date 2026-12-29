# AGENTS

## Repository Role

This repository is an AI Studio for game development: a shared agent/tooling
pipeline for creating game concepts, GDDs, assets, prototypes, release builds,
and liveops support.

The repository root is not a game. Templates live under `templates/`; reusable
feature packs live under `features/`; games are created under `games/`. Closed
prototypes are git tags.

## Communication

During execution, send required notices, blocking questions, short updates when
you find something important or change the plan, and risk/verification notes.
End with the final result.

## Reddit Posts

Before preparing a Reddit post for publication, read the target subreddit's
current rules in full, through the last rule, including any linked guidelines
that apply to the post. Check the complete draft against every rule before
calling it ready or publishing it. Verify posting eligibility, including any
limits tied to prior posts, and open the actual links to confirm they meet the
rules. If a rule blocks the post or compliance cannot be verified, explain that
before presenting the draft as ready or publishing it.

## Fast Iteration

Develop on the PC build: `node tools/game.mjs native --devapi` builds it. Use web
and Chrome only for a browser question or before a portal release.

Reach a screen or a game moment with a scenario: one script per path in the game's
`devapi/scenarios/`, any DevAPI commands plus screenshots and video. Look there
before writing one, extend what fits, and add a new file when the path will be
needed again; a one-off probe stays in `tmp/` and is deleted.
`node tools/game.mjs scenario <name>` builds the PC game and plays it from empty
saves; without a name it lists them. Open the pictures: a passing run proves the
steps, not the look. Play the ones your change touches, and `--all` before a
release. How to write one: `ai_studio/runtime_automation/README.md#scenarios`.
Never start `game.exe` directly: it opens the player's real saves. Measurements and
other sessions by hand: `ai_studio/runtime_automation/README.md#a-session-of-your-own`.

For a link to a phone or another device, only when the lead asks: `node tools/game.mjs tunnel`
gives a public one to the game's web build, `node ai_studio/game_tools/tunnel.mjs --dir <folder>`
to any other page; no other tunnel service. The link has no password: check the folder for
private files first, and stop the command when the lead is done.

Development runs draw 30 frames a second by default; vsync alone gives 240 on a 240 Hz
screen. Scenarios and `running_game` do it themselves, a run of another kind sets
`time.set_fps` or `g_nt_app.target_dt`. Take 60 or more when the game needs it: judging
motion or feel, video, a performance measurement, a build the lead plays.

When the GPU runs hot, above 90 °C (`nvidia-smi
--query-gpu=temperature.gpu --format=csv`), ease off: run one game at a time, let the
card cool between runs, and check without a picture what needs no eyes (unit tests,
`scenario <name> --no-pictures`). Below that, work as usual, at the 30 above. This is advice, not a gate.

`node tools/game.mjs test --only <ctest-name>` runs one test while you edit.

While editing, run the smallest relevant test; run the owner's checks when the
change is ready. Whole-Studio, all-tier and packaging checks belong to CI and
release, not to every game edit. Preview output is not freshness, capture or
release evidence.

`studio.mjs verify` runs queue per machine and may wait minutes for another
session, so start it in the background. Pass several domains to one run
(`--domain assets,features`).

Live games build the engine and `features/` from this checkout, so a change to
the engine pin or a shared feature runs `node ai_studio/game_tools/live_games.mjs`
before it merges, and the games' dependency records move with it.

## AI Studio

Reviewed AI pipeline modules live in `ai_studio/`. New AI-pipeline docs/tools
belong in the owning `ai_studio/` module; do not add new root-level compatibility
paths.

Mechanical gates and the advisory boundary are summarized in
`ai_studio/core_harness/README.md#enforcement-boundary`.

## Agent Roles

Reusable agent roles live in the active harness catalog. Codex custom agents
live in `.codex/agents/*.toml`; Claude agents live in `.claude/agents/*.md`.
Delegate only when an independent bounded packet materially reduces latency,
context load, or review risk. Keep coherent local work, including related
multi-file changes, with the lead when context transfer and reintegration would
cost more than direct work.

When delegating, use the closest existing role, a short
Task / Scope / Return / Stop packet, and integrate and verify the result. Reuse
an existing suitable agent instead of creating disposable roles. If host policy
requires explicit approval, ask once per chat/session and reuse that approval
while scope remains in this repository.

Review budget follows risk: mechanical documentation, moves, and obvious edits
need no independent reviewer; normal logic gets one; security, concurrency, and
release work gets two independent reviewers. Repeat review only after a
high-risk finding or contract change. A review packet is adversarial: assume the
change is wrong and look for bugs, regressions and missing checks. Reviewers get
the files and the evidence, never each other's conclusions.

Never poll agent lists or status; wait for the completion notice.

## Current Game

When the task is about a specific game, use the game id the user names or the task
makes clear; otherwise ask. Do not store game lore,
balance, roadmap, GDD detail, or per-game task state in `AGENTS.md`.

Game-specific knowledge, GDDs, reference lessons, playtest findings, and accepted
design facts live under `games/<game-id>/design/`. Use
`games/<game-id>/design/knowledge/` as that game's private knowledge base.

If there is no active game, do not start game implementation unless the lead
explicitly asks for it.

Parallel feature agents for a private game use
`ai_studio/workspace/feature_workspaces.mjs`; see
`ai_studio/workspace/README.md#parallel-feature-workspaces`. Do not make manual
Studio or game copies. A feature workspace starts from committed Studio/game
heads; source working-tree changes are intentionally not transferred.

## Hard Invariants

### Engine and code

- Use `external/neotolis-engine` public APIs before writing custom code.
- The engine working tree is read-only for agents. For a suspected engine
  problem, first establish where the root cause lives; a workaround that exists in
  a game or template does not settle it, because it may hide the real defect. If
  the cause is in the engine, convince the lead the fix is needed. Every engine
  change ships through an issue and PR in the engine repo, never a direct edit.
- Reuse before building from scratch. Before writing rendering, lighting, shadow,
  HUD/UI, physics, audio, or progression code for a game or prototype, inspect
  `features/README.md`, existing games under `games/` and `games/private/`, and
  the shared asset library (`ai_studio/assets/catalog/search.mjs`). Use existing
  `features/*` modules (`ui-kit`, `shader-programs`, `shadow-cascades`, `box3d`,
  `audio-core`, `scenes-core`, `graphics-quality`, etc.) and existing game visual
  stacks (including `games/new_game.mjs --from` derivatives), not hand-rolled
  substitutes or custom 2D HUD shaders. A new game starts from the closest
  existing one (`games/README.md`).
- Game/world/UI logic is Y-up; convert Y-down input/platform data only at boundaries.

### Saves

- Change `state/*.schema.json`, never the generated C: the build regenerates it.
- Write a migration only for a game with real players
  (`games/README.md#games-with-real-players`); for the others reset old saves.
- Change what a player owns only through the module's functions, never in the
  saved state. Contract: `features/game-state/references/contract.md`; items:
  `features/items-core/README.md`.
- Before removing or renaming an item real players own, write the migration for
  their saves.

### Performance

- Before speeding a game up, measure: `ai_studio/runtime_automation/performance.md`.
- DPR is never a performance lever: no agent lowers or caps device pixel ratio or
  the canvas resolution to meet a performance target, or proposes it as a fallback.
  Performance is met by removing rendering work; if that is not enough, report it
  to the lead.
- Release code is optimized for speed: never compiled or linked with `-Os`/`-Oz`
  or below `-O2`. A size budget is met by removing code or data. The game CLI
  fails any build, test, package or verify that breaks this
  (`ai_studio/game_tools/README.md#release-optimization-gate`).

### Text

- All user-visible text uses the engine text renderer with real fonts; no handmade
  `draw_text`.
- Russian copy writes `е`, never `ё`: packed fonts often lack that glyph, and the
  word renders with a hole. The loc generator refuses the letter
  (`features/localization`). Belarusian requires it and is exempt. Both languages
  still declare `ё` in their `alphabet`, so the font packs it for text the game
  did not write, such as a portal player name.

### Art and assets

- Source assets before generating: shared library, then free CC0/OFL sources, then
  generation.
- No programmer-art primitives as prototype visuals: raw code-built cubes,
  cylinders, or unlit shapes are forbidden for hero objects, vehicles,
  characters, weapons, or environments unless the lead explicitly asked for a
  greybox-only mechanics blockout. Pull ready GLB/texture/audio assets from the
  shared library or author/adapt them in Blender, and check
  live screenshots against existing Studio games before handoff.
- SVG/vector/procedurally drawn art is a direction mockup only. It never becomes a
  game asset unless the lead explicitly asked for or approved it; real game art
  goes through the asset pipeline (source-first, then raster generation).
- Every committed asset must have license, provenance, integrity, and `origin`.
- The public Studio and public games accept only assets cleared for public
  distribution. Private games keep needed licensed inputs in their own Git LFS
  when the license permits that storage and every reader has the required
  access. Record the license evidence and scope in the game. Keep the lead's
  grant for shipped purchased-pack exports in `assets/PURCHASED_EXPORTS.md`.
  If rights are unclear, preserve the original outside Git and document how
  a licensed developer can retrieve it.

### Disk and temporary files

- Keep the files needed to edit or reproduce a private game with the game.
  Follow [Editable project sources](#editable-project-sources). Existing
  Yandex Disk paths are migration references. New work needs no synced folder.
- Keep plaintext secrets and raw player data out of Git and Git LFS. For an
  owner-requested encrypted backup, store the recovery key separately and
  test decryption from the remote copy before local cleanup.
- Frame sequences (per-frame PNG, raw `.bgra`/`.yuv`, `.etl` traces) are
  intermediate: one 1080p take is 1-3 GB, and leftovers have filled the disk
  several times. Once a take is encoded to video or its verdict is recorded, the
  agent that produced it deletes the frames in the same task. Only the accepted
  take keeps its frames, and its doc names that folder; a rejected or superseded
  take keeps at most its video, recipe and receipt.
- Draft videos and screenshots in `tmp/` go the same way: when a round is judged,
  the agent that made it keeps the accepted variant and deletes the rest. For what
  is left, `node ai_studio/workspace/clean_drafts.mjs` lists old drafts and builds;
  its `--apply` needs the lead's yes.
- Delete your own temporary files with
  `node ai_studio/workspace/remove_temp.mjs <path>...`, as a separate command. It
  works only inside `tmp/`, `build/` and the session scratchpad. It cannot tell
  whose files they are, so name only what you made.
- A script that launches headless Chrome takes its `--user-data-dir` from
  `ai_studio/runtime_automation/chrome_profile.{mjs,py}` and disposes it in
  `finally`; never a bare `mkdtemp`. Windows will not delete a profile until
  Chrome has exited, so hand-rolled cleanup leaks 50-200 MB per run.

### Taskboard

- Only the lead creates Taskboard items, because what belongs on the board is the
  lead's decision about what the project is doing. An agent does not run
  `cli.mjs new project|epic|task` and does not write a new item file by hand, in
  any store unless the lead asks for it. Propose the work in the reply, name it,
  and wait. Updating an item the lead owns (status, log, closure evidence) stays
  allowed.

## Editable project sources

Use Git LFS by default for private game binary masters and all required
editable inputs, including linked dependencies and work needed to resume an
unfinished project. Store them in `art-source/binary/<area>/<work>/`. Keep
text, scripts, rights records, hashes and recovery instructions in ordinary
Git. Keep runtime files in their existing paths. Follow the
[storage and recovery procedure](ai_studio/assets/external_game_workfiles.md#approved-masters-in-git-lfs)
before adding sources or removing local originals.

## Game Test Policy

A tool is judged by its contract; a game is judged by how it plays, and its
numbers are design knobs that move on every iteration. Test the two differently.

In game code, cover what breaks silently: saves and migrations, state schema,
economy and progression math, item catalogs, packaging, platform SDK, analytics
contracts.

Never pin a design knob. Balance constants, spawn counts, world-layout digests,
render-target sizes, HUD offsets and player-facing copy are inputs to iteration;
asserting their exact value turns every design change into test repair. Assert
the invariant instead: a range, an ordering, monotonicity, non-emptiness, no NaN.

Where an exact value must still be watched for accidental drift, keep it as a
golden that one command re-records (`features/test-goldens`), never as a
hand-edited constant.

Gameplay feel, render output and UI layout are proven by a run and a screenshot,
not by a unit test.

Every test declares a tier, and the CTest label is the only record of it -- no
runner, lane or reader keeps a second list:

- `core` (the default): silent-failure logic. Runs on every edit and stays fast.
- `slow`: correct but expensive -- heavy fixtures, simulations, packaging.
- `taste`: pins player-facing output and moves with design; runs before release.

`node tools/game.mjs test` runs `core`; `--tier slow|taste` and `--all` widen it,
and a game's release lane runs everything.

Keep a `core` test within a few seconds. CTest runs tests side by side, so the
whole run waits for the longest one; `game.mjs test` names those over 5 seconds.

- Split a long test file into several tests by topic.
- Use the smallest data that still shows the bug: a small map, not the full one.
- Step game time; never wait for real time.
- Move a check that is needed but cannot be fast to `slow`; never drop it for speed.

Removing a knob-pinning test is maintenance, not lost coverage. Propose the list;
the lead approves it.

## Transcript Cost

Every tool result is re-read on every later request; output volume is a
recurring charge. Most bytes come from the shell, not from studio commands:

- Do not walk a tree by naming it (`rg --files tmp` overrides ignore rules);
  search with a glob and a limit, or `git ls-files <dir> | head -50`.
- When nothing is left to do but wait for a running command, wait long: in Codex
  `yield_time_ms` of 30000 or more, never 1000. The answer comes as soon as the
  command ends.
- Build and test through `tools/game.mjs`, never raw `cmake --build`.

Measurements and the weekly report: `ai_studio/core_harness/profiling/README.md`.

## Source Comments

The engine's rule (`external/neotolis-engine/AGENTS.md`, "Code style") applies to
every line of code in this repository, not only to the engine.

**A comment explains WHY, and only what the reader cannot derive from the code.**
Identifiers say what the code does.

Never write in source: task ids (`T0058`), dates, commit SHAs, PR or issue
numbers, quotes from the lead or any conversation, `(review fix)` / `Phase N` /
`CHUNK` / `hygiene` tags, test-name pins, or a narrative of what the code used to
do before a change. All of that belongs to the commit message and the taskboard
card, which is where a reader who needs history should be sent.

Do write: an invariant, an ownership or phase-order constraint, a unit or range,
or a short note on a non-obvious choice.

Length: one line preferred, two or three normal. A longer block is allowed only
when it carries a real system invariant that cannot be compressed without losing
it — never to narrate a change. If a block needs more than that to be understood,
the knowledge belongs in `games/<game-id>/design/knowledge/` or the owning
`ai_studio/` module, and the comment should point there.

## Context Routing

- `studio.mjs verify` and the map of Studio modules: `ai_studio/README.md`.
- Taskboard commands and rules: `ai_studio/taskboard/README.md`.
- Who owns a folder: `ai_studio/tree.json`; its rules:
  `ai_studio/architecture_map/README.md`.
- Creating, deriving or freezing a game: `games/README.md`; the blank starter:
  `templates/README.md`; shared modules: `features/README.md`.
- Reusable game-design knowledge: `ai_studio/game_design/knowledge_base/README.md`.
