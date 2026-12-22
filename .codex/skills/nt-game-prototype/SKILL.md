---
name: nt-game-prototype
description: "Build a new playable game prototype fast at Studio visual quality by reusing existing games' visual stacks, shared features/, the asset library, and Blender GLBs instead of programmer-art primitives or custom HUDs."
---

# NT Game Prototype

Build playable prototypes quickly without dropping below the Studio's visual or
architectural bar. The reuse and no-primitives rules in `AGENTS.md` ("Hard
Invariants") apply in full; this skill says how to meet them.

## 1. Audit before writing code

Read the [reuse stack](references/reuse-stack.md): it names the owner to reuse
for each need and ends with a two-minute discovery checklist. Then:

- Take the visual bar from the most mature sibling game: its
  `dependencies.json`, lighting stack, HUD theme and runtime screenshots.
- Check `features/README.md` for shared modules and
  `ai_studio/feature_testing/consumer/src/features/` for copyable references.
- Search the shared asset library before making anything:
  ```powershell
  node ai_studio/assets/catalog/search.mjs --query "<need>" --kind model --json
  node ai_studio/assets/gallery/pull.mjs --ids <asset-id> --to <game>/assets --apply
  ```

## 2. Pick the starting base

- **Prefer an existing visual stack.** When the prototype shares the 3D
  presentation, shaders, lighting or HUD style of a private game, derive from it:
  `node games/new_game.mjs --from games/private/<source-id> --id <new-id> --visibility private --require-visibility`.
  Ask the lead which game to use when it is unclear, or port its proven
  render/lighting/UI shell before building gameplay.
- **Use the blank starter (`templates/template`) only when the architecture
  genuinely differs.** Even then install `ui-kit`, `shader-programs`,
  `shadow-cascades` and `audio-core` from the start, plus `box3d` when rigid
  bodies are core.
- Always confirm public or private visibility with `--require-visibility`.

## 3. Fast playable slice loop

1. **Lock the visual direction early:** capture a first scene frame (or a cheap
   fake shot) with real meshes, shadows, grading and a `ui-kit` HUD before
   expanding content tables or secondary menus.
2. **One tight loop first:** the first 30 seconds -> tactile feedback -> reward
   -> first upgrade -> immediate power jump, before adding extra zones.
3. **Iterate fast** through `nt-game-iteration`: `core` tests for math and saves,
   a live run and screenshots for visuals and feel, and
   `node tools/build_web.mjs --preset wasm-debug --preview` for browser checks.

## 4. Visual gate before handoff

Inspect live screenshots (desktop, plus portrait phone for web targets) and
verify:

- Hero objects, props and world geometry are real sourced or Blender GLB meshes,
  unless the lead asked for a greybox.
- Shadows, hemisphere/rim lighting, color grading and grounded contact are
  visibly active.
- HUD and windows run on `features/ui-kit` with readable text in real fonts,
  proper icons and clear portal reserved zones (e.g. Poki Pill top-left).
- Hits, UI and world actions have sound when the genre needs it.
- WebGL2 loads with zero console or runtime errors.
- Side by side with the lead's references and existing Studio games, the frame
  belongs to the same visual quality tier. If it looks like programmer art, fix
  the visual stack or ask the lead which game or art kit to reuse; never hand off
  an ugly build as finished.

## Routing

- Reuse matrix and commands: [reuse stack](references/reuse-stack.md).
- Concept, GDD, and structured contracts: `nt-primary-gdd`.
- Feature extraction/integration: `nt-game-feature`.
- Asset search, licensing, and import: `nt-asset-workflow`.
- 3D modeling, recoloring, and review cards: `nt-blender-production`.
- HUD, windows, and responsive layout proof: `nt-game-ui-layout`.
- Day-to-day build/test/screenshot loop: `nt-game-iteration`.
- DevAPI captures and browser verification: `nt-runtime-automation`.
