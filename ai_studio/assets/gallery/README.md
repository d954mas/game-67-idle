# Asset Viewer (Gallery)

Browse the shared library, a template's or a game's assets, review a game's new files, and
move assets between a game and the library. In Studio Shell: `http://127.0.0.1:8765/asset_viewer/`.

The header picks the source: all assets of the library, a template, or a public game.
Private games are hidden until you opt in. Open one by its game id, never by a raw
`games/<id>/assets` path: the id runs the private-game preflight first.

After files change, press `Refresh`; for thumbnails, `Refresh previews`. Nothing is watched.

## Commands

```powershell
node ai_studio/assets/gallery/build_review.mjs --mode library
node ai_studio/assets/gallery/build_review.mjs --mode review --game <id> --base <git-ref>
node ai_studio/assets/gallery/build_review.mjs --mode scan --path <asset-dir>
node ai_studio/assets/previews/render_library_previews.mjs --pack <pack>
```

`build_review.mjs` writes a folder with the page, its media and a review manifest. Share the
whole folder; the 3D view needs internet.

Promotion and reuse; both are a dry run without `--apply`:

```powershell
node ai_studio/assets/gallery/promote.mjs --manifest <review-manifest.json> --ids <ids> --source <source> --license <license> --origin <mine|ai|sourced>
node ai_studio/assets/gallery/pull.mjs --ids <asset-ids> --to <game>/assets
```

`pull.mjs` puts a publishable asset under the game's `packs/` and any other under
`restricted/packs/`. Promote only when the license and provenance are clear:
`../licenses/README.md` lists the metadata.
