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
- `tools/`: image, audio, Blender, texture, conversion, video and Meshy tools.
- `fonts/`: shared OFL fonts that games build from.
- `external_game_workfiles.md`: where authoring masters and heavy workfiles live.

Global libraries are registered in `sources/libraries.json`; templates and games
come from their identity manifests. Nothing scans the repository to guess a source.

The index and the previews refresh only when asked. Do not add filesystem watching.

This repository is public: paid, private, unknown-license and non-redistributable
binaries stay out of git (`licenses/README.md`).
