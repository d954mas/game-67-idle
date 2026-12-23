# Assets

Sourcing, storing, checking and preparing game assets. Search the shared library
first; the order of work is in `.codex/skills/nt-asset-workflow/SKILL.md`.

- `gallery/`: the Asset Viewer: browse sources, review game assets, promote and pull.
- `catalog/`: search and the generated SQLite index of each source.
- `sources/`: registration of the shared libraries, template and game sources.
- `manifests/`: the Pack Manifest format and the tracked-binary inventory.
- `intake/`: stage, accept and reject candidates.
- `licenses/`: licence decisions and the repository guard.
- `previews/`: the preview cache.
- `items_viewer/`: the viewer and editor of a game's item catalog.
- `style_lock/`: a game's art contract and the style lock made from it.
- `fonts/`: shared OFL fonts that games build from.
- `external_game_workfiles.md`: where authoring masters and heavy workfiles live.

Tools that work on files, under `tools/`:

- `image/`: generation and background removal.
- `blender/`: review renders, checks, retargeting and the vertex-colour bake.
- `audio/`: import, MP3 export and tagging of sounds.
- `video/`: background removal from frames.
- `model/meshy/`: the paid Meshy client. It is a dry run until you confirm the credits.
- `conversion/obj_to_glb.py`: OBJ/MTL to GLB in Blender.
- `textures/audit_tileable_texture.py`: seams of a repeated texture.
- `lib/`: atomic writes and the shared colour distance for the Python tools.

Tools write to `tmp/`; an accepted file enters a game or the library through intake.

## Sources

Global libraries are registered in `sources/libraries.json` and may live outside the
repository. Templates and public games come from their identity manifests, and their
`folder` and `assets` paths stay repo-relative, without `..`. Private games appear only
after an explicit opt-in. Nothing scans the repository to guess a source.

The index and the previews refresh only when asked. Do not add filesystem watching.

This repository is public: paid, private, unknown-license and non-redistributable
binaries stay out of git (`licenses/README.md`).
