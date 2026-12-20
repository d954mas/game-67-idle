# AGENTS

## Repository Role

This repository is an AI Studio for game development: a shared agent/tooling
pipeline for creating game concepts, GDDs, assets, prototypes, release builds,
and liveops support.

The repository root is not a game. Templates live under `templates/`; reusable
feature packs live under `features/`; games are created under `games/`. Closed
prototypes are git tags.

## Communication

Minimize optional commentary. During execution, send only required notices,
blocking questions, meaningful progress updates, risk/verification notes, and
the final result.

## Reddit Posts

Before preparing a Reddit post for publication, read the target subreddit's
current rules in full, through the last rule, including any linked guidelines
that apply to the post. Check the complete draft against every rule before
calling it ready or publishing it. Verify posting eligibility, including any
limits tied to prior posts, and open the actual links to confirm they meet the
rules. If a rule blocks the post or compliance cannot be verified, explain that
before presenting the draft as ready or publishing it.

## Playgama Publishing Preferences

For the lead's games on Playgama, enable distribution to all available partner
platforms and leave partner exclusions empty. Select Plain JS for Studio HTML5
builds, including builds with a WebAssembly runtime. Verify both settings after
saving a draft.

## Fast Iteration

Fast local feedback is a priority. Use incremental builds, local preview and
the smallest relevant test selection while editing. Run owner checks when the
change is ready; reserve complete Studio and release proof for their CI/release
boundaries. Do not repeat whole-Studio, all-tier or packaging checks after each
game edit. Preview output is not freshness, capture or release evidence.

Live games build the engine and `features/` from this checkout, so a change to
the engine pin or a shared feature runs `node ai_studio/game_tools/live_games.mjs`
before it merges, and the games' dependency records move with it.

## AI Studio

`ai_studio/` is the target home for reviewed AI pipeline architecture: core
harness, agents, skills, tools, architecture maps, asset workflows, technical
workflows, and future production modules.

Reviewed AI pipeline modules live in `ai_studio/`. New AI-pipeline docs/tools
belong in the owning `ai_studio/` module; do not add new root-level compatibility
paths.

Mechanical gates and the advisory boundary are summarized in
`ai_studio/core_harness/workflow/README.md#enforcement-boundary`.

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
high-risk finding or contract change.

## Current Game

Current game context lives under `games/<game-id>/`.

When the task is about a specific game, use the explicit game id from the user or
infer it only when there is exactly one game folder. Do not store game lore,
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

- Engine boundary: use `external/neotolis-engine` public APIs before custom code.
- Reuse before building from scratch: before writing rendering, lighting,
  shadow, HUD/UI, physics, audio, or progression code for a game or prototype,
  inspect `features/README.md`, existing games under `games/` and
  `games/private/`, and the shared asset library
  (`ai_studio/assets/catalog/search.mjs`). Reuse existing `features/*` modules
  (`ui-kit`, `shader-programs`, `shadow-cascades`, `box3d`, `audio-core`,
  `scenes-core`, `graphics-quality`, etc.) and existing game visual stacks
  (including `games/new_game.mjs --from` derivatives) instead of hand-rolling
  local substitutes or custom 2D HUD shaders. Follow
  `.codex/skills/nt-game-prototype/SKILL.md` for new prototypes.
- No programmer-art primitives as prototype visuals: raw code-built cubes,
  cylinders, or unlit shapes are forbidden for hero objects, vehicles,
  characters, weapons, or environments unless the lead explicitly asked for a
  greybox-only mechanics blockout. Pull ready GLB/texture/audio assets from the
  shared library or author/adapt them via `nt-blender-production`, and check
  live screenshots against existing Studio games before handoff.
- The engine working tree is read-only for agents. Suspected engine problem:
  first establish where the ROOT CAUSE lives — the existence of a game/template
  workaround does not settle it (a workaround can be a hack that leaves the
  real defect in the engine). If the root cause is in the engine, convince the
  lead the fix is needed; every engine change ships only through an issue and
  PR in the engine repo — never a direct edit.
- Game/world/UI logic is Y-up; convert Y-down input/platform data only at boundaries.
- All user-visible text uses the engine text renderer with real fonts; no handmade
  `draw_text`.
- Russian copy writes `е`, never `ё`. A packed font is the first place that glyph
  goes missing, and the word then renders with a hole; the loc generator refuses
  the letter (`features/localization`). Belarusian, which requires it, is exempt —
  and both languages must still declare `ё` in their `alphabet`, so the font packs
  it for the text the game did not write: a portal player name, a Belarusian line.
- Source assets before generating: shared library, then free CC0/OFL sources, then
  generation.
- SVG/vector/procedurally drawn art is a direction mockup only. It never becomes a
  game asset unless the lead explicitly asked for or approved it; real game art
  goes through the asset pipeline (source-first, then raster generation).
- Release code is optimized for speed: never compiled or linked with `-Os`/`-Oz`
  or below `-O2`. A size budget is met by removing code or data. The game CLI
  fails any build, test, package or verify that breaks this
  (`ai_studio/game_tools/README.md#release-optimization-gate`).
- DPR is never a performance lever: no agent lowers or caps device pixel ratio or
  the canvas resolution to meet a performance target, or proposes it as a fallback.
  Performance is met by removing rendering work; if that is not enough, report it
  to the lead.
- Every committed asset must have license, provenance, integrity, and `origin`.
- Paid or non-redistributable binaries never enter git. One exception, granted
  by the lead per game: a private game repository whose
  `assets/PURCHASED_EXPORTS.md` records that grant may track its own
  game-ready exports of purchased packs (re-coloured GLBs, atlases, retargeted
  clips), and only those the game ships. Source archives of purchased or
  restricted packs (including ZIP, FBX and Blender files) and unused pack
  content never enter Git or Git LFS.
- A script that launches headless Chrome takes its `--user-data-dir` from
  `ai_studio/runtime_automation/chrome_profile.{mjs,py}` and disposes it in
  `finally`; never a bare `mkdtemp`. Each profile grows to 50-200 MB and Windows
  will not delete it until Chrome has exited, so a hand-rolled cleanup leaks one
  profile per run into the system temp folder.
- Frame sequences (per-frame PNG, raw `.bgra`/`.yuv`, `.etl` traces) are
  intermediate. Once a take is encoded to video or its verdict is recorded, the
  agent that produced it deletes the frames in the same task; only the accepted
  take keeps its frames, and its doc names that folder. A rejected or superseded
  take keeps at most its video, recipe and receipt. One 1080p take is 1-3 GB of
  frames, and leftovers have filled the disk several times.
- Heavy authoring workfiles that are not themselves shipping game assets live
  under the synchronized `<YandexDisk>/gamedev/games/<game-id>/` workspace;
  game repositories keep their scripts, provenance, manifests and hashes.
  See Editable project sources for approved project-owned masters.
- Only the lead creates Taskboard items. An agent does not run
  `cli.mjs new project|epic|task` and does not write a new item file by hand, in
  any store. What belongs on the board is the lead's decision about what the
  project is doing; an agent that adds its own cards is making that decision
  instead of asking. Propose the work in the reply, name it, and wait.
  Two things stay allowed: updating an item the lead owns — status, log, closure
  evidence, quality — which is how work gets reported, and creating items inside
  `/to-spec` or `/to-tickets`, where the lead invoking the skill IS the request.

## Editable project sources

- Preserve the editable source of approved work that the team may need to
  revise. In a private game, put project-owned binary masters in
  `art-source/binary/<area>/<work>/` for Git LFS, regardless of extension.
  This covers 3D, layered artwork, animation, video, audio and other projects.
  Store scripts, text-based sources, rebuild instructions, provenance and
  checksums outside the binary subtree in ordinary Git.
- Keep shipping assets and approved exports (including Steam PNGs, logos,
  clean renders and PNG layers) in their normal Git paths. Use stable names
  for revisions. Both Git and LFS preserve history. Never migrate history
  or turn on repository-wide filters just to archive a master.
- Check rights and embedded content before committing. The directory grants
  no redistribution rights. Never include third-party restricted originals,
  purchased source packs, secrets, caches, autosaves or rejected experiments.
  A new public game must explicitly clear its sources for publication.
- Run `git lfs install --local` once in the game repo before adding masters.
  Verify `git check-attr filter -- <path>`, `git lfs ls-files` and the staged
  pointer before pushing. Verify retrieval with `git lfs pull` and compare
  hashes. Document the editing application, dependencies and export paths.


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

Removing a knob-pinning test is maintenance, not lost coverage. Propose the list;
the lead approves it.

## Transcript Cost

Every tool result is re-read on every later request; output volume is a
recurring charge. Most bytes come from the shell, not from studio commands:

- Do not walk a tree by naming it (`rg --files tmp` overrides ignore rules);
  search with a glob and a limit, or `git ls-files <dir> | head -50`.
- Read the range, not the file.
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

- Pi feature-work chain (grill, spec, tickets, implement): `.pi/APPEND_SYSTEM.md`.
- Workflow and commands: `ai_studio/README.md`.
- Reusable agent roles: the active harness catalog, such as `.codex/agents/`
  or `.claude/agents/`.
- Task/status state: `ai_studio/taskboard/README.md` and the taskboard.
- AI Studio architecture: `ai_studio/README.md`, `ai_studio/tree.json`, and
  `ai_studio/architecture_map/README.md`.
- Templates, games, and features: `templates/README.md`, `games/README.md`,
  and `features/README.md`.
- Fast high-quality prototyping & reuse rules:
  `.codex/skills/nt-game-prototype/SKILL.md` (and `nt-game-iteration` for
  ongoing edits).
- Shared reusable game-development knowledge: `ai_studio/game_design/knowledge_base/README.md`.
- Game-specific design knowledge and GDDs:
  `games/<game-id>/design/README.md`.
- Detailed engine, workflow, validation, subagent, asset, and release procedures:
  load the matching `ai_studio/` module, doc, or skill only when the task needs it.
