---
name: nt-game-prototype
description: "Build a new playable game prototype fast at Studio visual quality by reusing existing games' visual stacks, shared features/, the asset library, and Blender GLBs instead of programmer-art primitives or custom HUDs."
---

# NT Game Prototype

Build playable prototypes quickly without dropping below the Studio's visual or
architectural bar. Reuse proven Studio modules, sibling game visual stacks, and
real 3D/2D/audio assets before writing new code.

## 0. Audit Before Writing Code (Mandatory)

Never write a custom renderer, lighting shader, 2D HUD shader, physics loop, or
code-built primitive scene from scratch before checking what already exists:

1. **Inspect existing Studio games (`games/` and `games/private/`):** Check the
   most mature sibling game's `dependencies.json`, render/lighting stack (sun
   shadows, hemisphere/rim lighting, post color grading, sky, materials), HUD
   theme/style, and runtime evidence screenshots to lock in the visual bar.
2. **Inspect shared modules (`features/README.md`):** Reuse in-place modules
   from `features/` and copyable references from
   `ai_studio/feature_testing/consumer/src/features/`. See
   [reuse stack](references/reuse-stack.md).
3. **Search the shared asset library first:** Thousands of ready GLB models,
   textures, icons, and SFX already exist in the Studio catalog:
   ```powershell
   node ai_studio/assets/catalog/search.mjs --query "<need>" --kind model --json
   node ai_studio/assets/gallery/pull.mjs --ids <asset-id> --to <game>/assets --apply
   ```

## 1. Pick the Starting Base

- **Prefer deriving from an existing visual stack:** When a new private
  prototype shares the 3D presentation, shaders, lighting, or HUD style of an
  existing private game, derive from it with
  `node games/new_game.mjs --from games/private/<source-id> --id <new-id> --visibility private --require-visibility`
  (or ask the lead which existing game to use as the visual base), or port its
  proven render/lighting/UI shell before building new gameplay.
- **Blank starter (`templates/template`) only when architecture genuinely
  differs:** Even then, install the Studio feature stack (`ui-kit`,
  `shader-programs`, `shadow-cascades`, `audio-core`, plus `box3d` when rigid
  bodies are core) from the start instead of hand-rolling local substitutes.
- Always confirm public vs private visibility with `--require-visibility`.

## 2. Visual & Reuse Hard Rules

- **No programmer-art primitives:** Never ship raw code-built cubes, cylinders,
  or unlit shapes for hero objects, vehicles, characters, weapons, props, or
  environments unless the lead explicitly asked for a greybox-only mechanics
  blockout. Pull real GLBs from the asset library first; author or adapt missing
  hero meshes via `nt-blender-production` (`review.py` card at the game camera).
- **No hand-rolled HUD or 2D rect shaders:** Build HUDs, modals, world labels,
  and responsive layouts on `features/ui-kit` (`ui_metrics()`, SDF shapes or
  slice9 art, `ui_world_label`, real icons, `nt_text_renderer` with real fonts)
  and `features/scenes-core`. Respect portal reserved zones (e.g. Poki Pill
  top-left). Follow `nt-game-ui-layout`.
- **Real lighting, shadows, and grade:** Render meshes through engine
  `nt_mesh_renderer` / `nt_skinned_mesh_renderer` with `features/shader-programs`
  and `features/shadow-cascades` (cascaded sun shadows, linear hemisphere/rim
  lighting, post color grading, contact grounding).
- **Real physics & audio when the genre needs them:** Wire `features/box3d` for
  3D rigid-body destruction/tumbling and `features/audio-core` for hit/UI/world
  SFX instead of ad-hoc physics hacks or silent builds.

## 3. Fast Playable Slice Loop

1. **Lock visual direction early:** Capture a first scene frame (or cheap fake
   shot) with real meshes, shadows, grading, and `ui-kit` HUD before expanding
   content tables or secondary menus.
2. **One tight loop first:** Nail the first 30 seconds -> tactile feedback ->
   reward -> first upgrade -> immediate power jump before adding extra zones.
3. **Iterate fast:** Use `nt-game-iteration` (`node tools/game.mjs test` for
   `core` silent-failure math/saves; live run + screenshots for visuals/feel;
   `node tools/build_web.mjs --preset wasm-debug --preview` for browser checks).

## 4. Fail-Closed Visual Gate Before Handoff

Before presenting a prototype to the lead, inspect live runtime screenshots
(desktop + portrait phone for web targets) and verify:

- Hero objects, props, and world geometry are real sourced/Blender GLB meshes
  (zero bare code cubes/cylinders unless greybox was explicitly requested).
- Real shadows, lighting, color grading, and grounded contact are visibly active.
- HUD and windows run on `features/ui-kit` with readable outlined text, proper
  icons, and clear portal safe areas.
- WebGL2 loads cleanly with zero console/runtime errors.
- Side-by-side against the lead's references AND existing Studio games, the
  frame belongs to the same visual quality tier. If it looks like programmer
  art, fix the visual stack or stop and ask the lead which existing game/art kit
  to reuse — never hand off an ugly build as finished.

## Routing

- Reuse matrix and commands: [reuse stack](references/reuse-stack.md).
- Concept, GDD, and structured contracts: `nt-primary-gdd`.
- Feature extraction/integration: `nt-game-feature`.
- Asset search, licensing, and import: `nt-asset-workflow`.
- 3D modeling, recoloring, and review cards: `nt-blender-production`.
- HUD, windows, and responsive layout proof: `nt-game-ui-layout`.
- Day-to-day build/test/screenshot loop: `nt-game-iteration`.
- DevAPI captures and browser verification: `nt-runtime-automation`.
