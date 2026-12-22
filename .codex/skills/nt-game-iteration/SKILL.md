---
name: nt-game-iteration
description: "Change a game and see it work: pick the game's own build/run/test commands, the smallest check, and a screenshot for anything visible. Use for ordinary game edits, not portal releases."
---

# NT Game Iteration

Commands and presets are in the game's `README.md` and, where it exists, its
`AGENTS.md`; accepted decisions are in `design/knowledge/`. Run game commands from
the game root and Studio commands from the Studio root. A private game is its own
repository: commit there.

Before adding rendering, UI, physics or audio code, look for a ready module in
`features/README.md` and in sibling games.

## Choose the smallest check

| Change | Check |
| --- | --- |
| One native contract | `node tools/game.mjs test --only <ctest-name>` (repeat `--only`) |
| Routine logic, ready to hand over | `node tools/game.mjs test` (the `core` tier) |
| Expensive fixtures, packaging | `node tools/game.mjs test --tier slow` |
| Anything a player sees: UI, layout, art, feel | a run plus a screenshot (below); a unit test does not prove it |
| Shaders | the `core` run lists shader findings; fix the ones you touched (`ai_studio/shaders/check_shaders.md`) |
| What a web game loads or keeps in memory | `node ai_studio/game_tools/web_memory_budget.mjs --site <dir>` against `content/web_budget.json` |
| Browser-only behaviour | `node ai_studio/runtime_automation/preview_game.mjs --game <id> --preset wasm-devapi-debug`; never release evidence |

Build through `tools/game.mjs`, never raw `cmake --build`. Read a failed check's
log instead of rerunning with `--verbose`.

## Look at it

`node tools/game.mjs shot` builds the PC game, starts it with empty saves, takes one
frame and closes it, in a few seconds. Drive the scene first with DevAPI commands,
in order; `--frames <n>` waits before the picture, `--arg` passes a flag to the game:

```powershell
node tools/game.mjs shot --do "ui.tree"
node tools/game.mjs shot --do "ui.click id=<name from ui.tree>" --frames 60 --out tmp/after.png
```

Open the image and compare it with accepted captures and the Studio's other games.
For a long session with one running game, and for `endpoints` and
`command.describe`: `nt-runtime-automation`; layout changes: `nt-game-ui-layout`.

Scratch captures stay in the game's ignored `build/` or `tmp/`; anything cited later
goes to `design/knowledge/` or `.ai_studio/evidence/`.
