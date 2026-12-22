# Source Library Commands

License decisions and required credit: `restricted-assets.md`.

## Where things live

- External sources are registered in `ai_studio/assets/sources/libraries.json`.
- Generated indexes, snapshots and previews: `tmp/ai_studio/assets/`.
- A game copies the selected assets into its own asset root and keeps the source
  asset id; nothing loads from the library at runtime.

## Search and browse

```powershell
node ai_studio/assets/catalog/search.mjs --query "<need>" --kind <model|texture|material|audio|font|ui> --json
node ai_studio/assets/catalog/search.mjs --source-path templates/template/assets --source-type local --query "<need>" --json
powershell.exe -NoProfile -ExecutionPolicy Bypass -File ai_studio/studio_shell/start_site_windows.ps1 -Restart -Open
```

Search reads the generated index; add `--refresh` only after files or manifests
changed. The viewer is at `http://127.0.0.1:8765/asset_viewer/`.

## Pull into a game

```powershell
node ai_studio/assets/gallery/pull.mjs --ids <asset-id> --to <game>/assets --apply
```

Without `--apply` it is a dry run. It routes paid and non-publishable assets
itself.

## Take in new assets

```powershell
node ai_studio/assets/intake/stage.mjs --source-root <asset-source> --input <file-or-folder> --source <source> --slug <candidate>
node ai_studio/assets/intake/accept.mjs --source-root <asset-source> --source <source> --slug <candidate> --file <relative-file> --pack <pack-id> --asset-id <id> --kind <kind> --license <license>
node ai_studio/assets/intake/reject.mjs --source-root <asset-source> --source <source> --slug <candidate>
```

`stage` records provenance and hashes only. `accept` writes the pack manifest
under `packs/` or `restricted/packs/` by the license decision and moves the
candidate from `_incoming/` to `_accepted/`. Pass what is known:
`--license-url`, `--source-page-url`, `--author-vendor`, `--license-kind`, and
for custom, private or unknown licenses `--commercial-use`,
`--modification-allowed`, `--redistribution-allowed`, `--publish`.

## Promote to the library

Only after license and provenance are clear:

```powershell
node ai_studio/assets/gallery/promote.mjs --manifest <review-manifest.json> --ids <ids> --source <source> --license <license> --origin <mine|ai|sourced> --apply
```

Required metadata: `origin`; license name and URL/file; `license_kind` (`cc`,
`spdx`, `custom`, `private`, `unknown`); `publish`, `redistribution_allowed`,
`commercial_use`, `modification_allowed`; source page/path and author/vendor when
known; `credit_text` when attribution is required; title, description, tags,
kind, and the pack if it belongs to one.
