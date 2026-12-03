# Prototype Reuse Stack

Consult this table before creating any renderer, UI, physics, audio, or asset
code in a new game or prototype.

| Need | Reuse First (Owner) | Avoid (Anti-Pattern) |
| --- | --- | --- |
| Project scaffold (same visual bar as existing private game) | `node games/new_game.mjs --from games/private/<source-id> --id <id> --visibility private --require-visibility` | Starting from blank `templates/template` and re-inventing lighting/UI from scratch |
| Project scaffold (new architecture) | `node games/new_game.mjs --id <id> --template template --visibility public\|private --require-visibility` + immediately wire `features/*` | Staying on blank `blank_renderer.c` and writing custom one-off graphics code |
| 3D models, vehicles, characters, props, icons, SFX | Shared asset library: `node ai_studio/assets/catalog/search.mjs --query "<need>" --kind <model\|texture\|audio> --json` -> `node ai_studio/assets/gallery/pull.mjs --ids <id> --to <game>/assets --apply` | Code-generated unit cubes/cylinders (`build_cube_mesh`, `build_cyl_mesh`) for hero art |
| Custom / modular / destructible 3D meshes | `nt-blender-production` (`run_blender.py`, `review.py --beside ...`, `PaletteAtlas`, GLB exports packed by `build_packs.c`) | Hand-coded vertex arrays in C for cars, weapons, characters, or buildings |
| 3D mesh rendering | Engine `nt_mesh_renderer` / `nt_skinned_mesh_renderer` + `nt_mesh_comp` / `nt_transform_comp` / `nt_material_comp` | Custom raw GL vertex/instance renderers duplicating engine mesh pipelines |
| Lighting, shadows & color grade | `features/shader-programs` + `features/shadow-cascades` + `features/graphics-quality` + sibling game's proven `scene_light` / `post_grade` shader stack | Flat unlit `nt_shape_renderer` or ad-hoc single-directional ambient shader with no shadows |
| HUD, buttons, modals, world labels, responsive scaling | `features/ui-kit` (`ui_theme`, `ui_metrics`, `ui_shape` SDF plates or `gen_ui_kit.py` slice9, `ui_world_label`, `ui_hint`, `ui_ad`) + `features/scenes-core` + `nt_text_renderer` | Custom 2D rounded-rect shader (`k_ui_vs`/`k_ui_fs`), hardcoded pixel coordinates, or missing phone layout |
| 3D rigid-body physics & debris | `features/box3d` (`box3d_enable(target)`, `b3*` API for native + WASM) | Fragile hand-rolled Euler bounce hacks when real collisions/stacking/debris matter |
| Audio (SFX + streamed music) | `features/audio-core` + sourced SFX from asset library | Silent prototypes or custom WebAudio/miniaudio wrappers |
| Persistent saves & DevAPI state | `features/game-state` (schema-first `state/*.schema.json`) | Ad-hoc JSON or `localStorage` code |
| Items, inventory, currencies, progression | `features/items-core`, `features/progression-core`, `features/game-events` | Duplicated currency/upgrade plumbing when item/track contracts fit |
| Localization & fonts | `features/localization` + real TTF packed via `nt_builder_add_font` (Russian copy uses `е`, never `ё`, while keeping `ё` in alphabet) | Hardcoded copy without font/glyph planning or handmade `draw_text` |
| Portal / WebGL2 delivery | `features/platform-sdk` + `node tools/build_web.mjs --preset wasm-debug --preview` / `node tools/game.mjs build --target <portal>` | Raw `cmake --build` or skipping real browser WebGL2 verification |

## Pre-Code Discovery Checklist (2 Minutes)

1. List existing games (`games/`, `games/private/`) and read the closest sibling
   game's `dependencies.json` and render/UI overview.
2. Open 1–2 existing runtime screenshots from that game so the visual bar is
   concrete, not abstract.
3. Run `search.mjs` for every hero asset category the prototype needs (models,
   textures, icons, SFX).
4. Decide explicitly with the lead if any missing hero art should be pulled from
   an existing game kit, generated/authored in Blender (`nt-blender-production`),
   or temporarily greyboxed.
5. Keep private game identifiers, paths, and evidence strictly inside private
   game repositories — never copy them into tracked Studio docs or skills.
