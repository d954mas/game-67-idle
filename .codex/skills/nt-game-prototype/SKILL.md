---
name: nt-game-prototype
description: "Build a new playable game prototype fast at Studio visual quality by reusing existing games' visual stacks, shared features/, the asset library, and Blender GLBs instead of programmer-art primitives or custom HUDs."
---

# NT Game Prototype

The reuse and no-primitives rules in `AGENTS.md` ("Hard Invariants") apply in full;
this skill says how to meet them.

## Before code

- Read the lead's decisions about similar games: agent memory, and
  `design/knowledge/` of the closest sibling. Do not repeat what was rejected.
- Open one or two runtime screenshots of that sibling and its `dependencies.json`:
  they set the visual bar and the module list.
- Search the asset library for every hero model, texture, icon and sound. Agree with
  the lead what to do about hero art it lacks.
- Keep private game names, paths and evidence out of tracked Studio files.

## Starting base

Prefer a derivative of the game whose 3D look, lighting or HUD is closest; ask the
lead which one when it is unclear:

```powershell
node games/new_game.mjs --from games/private/<source-id> --id <new-id> --visibility private --require-visibility
```

Use the blank starter (`--template template`) only when the architecture genuinely
differs, and install the modules below from the start.

## What to reuse

| Need | Take |
| --- | --- |
| Models, textures, icons, sounds | `node ai_studio/assets/catalog/search.mjs --query "<need>" --kind <model\|texture\|audio> --json`, then `node ai_studio/assets/gallery/pull.mjs --ids <id> --to <game>/assets --apply`; licenses and own models: `nt-asset-workflow` |
| Mesh rendering | engine `nt_mesh_renderer`, `nt_skinned_mesh_renderer` with `nt_mesh_comp`, `nt_transform_comp`, `nt_material_comp` |
| Light, shadows, color grading | `features/shader-programs`, `features/shadow-cascades`, `features/graphics-quality`, and the sibling game's scene lighting |
| HUD, windows, world labels | `features/ui-kit`, `features/scenes-core`, `nt_text_renderer`; layout: `nt-game-ui-layout` |
| Rigid bodies, debris | `features/box3d` |
| Sound and music | `features/audio-core` |
| Saves | `features/game-state` |
| Items, currencies, progression | `features/items-core`, `features/progression-core`, `features/game-events` |
| Languages and fonts | `features/localization` with real TTF fonts |
| Portals and web | `features/platform-sdk`; before a portal release only: `node tools/build_web.mjs --preset wasm-debug --preview` |

`features/README.md` lists the rest.

## Order

1. First frame: real meshes, shadows, grading and a `ui-kit` HUD, or a cheap fake
   shot, before content tables and secondary menus.
2. One short playable loop of this game, with sound and feedback, before more content.
3. Everyday edits and checks: `AGENTS.md`, "Fast Iteration".

## Before showing it

Look at live screenshots, portrait phone too when the game targets phones, beside
the lead's references and the Studio's finished games:

- hero objects and the world are real models, grounded by shadows and lighting;
- text is readable, and the HUD leaves the portal's reserved zones free;
- the PC build runs without errors; a web build only before a portal release.

If the frame looks like programmer art, fix it or ask the lead which game or kit to
reuse; do not hand it over as finished.
