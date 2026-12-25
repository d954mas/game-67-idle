# Pack Manifest

Editable pack format for AI Studio asset sources.

Each reviewed pack is a folder with `pack.json`, `assets.jsonl` and the files. The catalog
builds its search index from them (`../catalog/README.md`).

This module also owns the repository-wide check of tracked binaries:
`tracked_binary_inventory.json` classifies every tracked file with a known binary extension
and points to the metadata of its owner. The command is
`../licenses/restricted_assets_guard.mjs`.

## Layout

```text
<asset-source>/packs/<pack-id>/             publishable
<asset-source>/restricted/packs/<pack-id>/  paid, private or unknown license
  pack.json  assets.jsonl  files/  previews/  licenses/
```

`pack.json` describes metadata shared by all records in the pack:

```json
{
  "pack": "starter-props",
  "title": "Starter Props",
  "source": "local",
  "kind": "model",
  "origin": "mine",
  "license": "CC0",
  "license_kind": "cc",
  "source_page": "https://example.com/pack",
  "author_vendor": "Example Artist",
  "attribution_required": "false",
  "notice_required": "false",
  "genre": ["prototype"],
  "style": ["low-poly"],
  "tags": ["props", "starter"],
  "description": "Small reusable starter props."
}
```

`assets.jsonl` stores one asset per line:

```jsonl
{"asset_id":"starter__crate__cc0","title":"Crate","description":"Reusable wooden crate.","kind":"model","resource":"files/crate.glb","preview":"previews/crate.webp","tags":["crate","wood"]}
```

Paths in `assets.jsonl` are relative to the pack directory. They must not escape
the pack directory. Pack metadata is inherited by each asset and asset-level
fields may refine it.

Template and game-local sources may also describe files that already live in the
source root because game code loads them from stable local paths. Use explicit
source-root fields instead of escaping the pack directory:

```jsonl
{"asset_id":"template__button__cc0","kind":"ui","source_resource":"ui/button.png","source_preview":"ui/button.png"}
```

`source_resource`, `source_preview`, and `source_model` are relative to the asset
source root, not the pack directory. Use them only when the file intentionally
stays in a game/template path such as `ui/`, `meshes/`, `audio/`, or `fonts/`.

A model whose GLB carries no material image but samples a palette or atlas by UV
names that image in `texture` (pack-relative, often another row's file) or
`source_texture`, so previews render it in colour:

```jsonl
{"asset_id":"kit__bag__own","kind":"model","resource":"files/kit__bag__own/bag.glb","texture":"files/kit__bag-palette__own/bag-palette.png"}
```

Credit, notice and publishing fields: `../licenses/README.md`.

Repository-tracked binary rows also carry `classification`, `provenance`,
`origin`, `sha256`, and `bytes`. Supported classifications are
`product-asset`, `generated-procedural-output`, `test-fixture`, and `font`;
gitlinks are recorded separately as `external-boundary`. Origin is the exact
enum `mine | ai | sourced`; source URLs belong in `source_page`. Unknown
provenance or license is represented as an explicit pending record and fails
the guard until the lead records a disposition. Never replace missing evidence
with a guessed source or license.

Owner-local repository license documents are declared in inventory
`evidence_files` so a new evidence document can validate before staging; after
commit it is also a normal tracked path. Evidence paths must remain inside the
repository and exist. Local paths never belong in `license_url`.

## Game release inputs

Games declare binary release inputs in `assets/release_inputs.json` with schema
`ai_studio.game_release_assets.v1`. `inputs` remains the required pack-builder
list: it must agree exactly with explicit binary literals consumed by
`src/build_packs.c`. A builder may instead read `assets/release_inputs.json` and
pack every path in it; it must then fail on a path it has no use for.

`standalone_inputs` is an optional list for tracked binary assets
that ship outside an `.ntpack`, such as a web loading image. It uses the same
unique safe `assets/...` path rules, metadata, license, provenance, hash, byte
size, regular-file, root-confinement, and Git-tracking checks as `inputs`.
Standalone paths cannot overlap `inputs` and are included in stale-metadata
checks. They must also be a literal source of a bounded local web staging call
in `cmake/GamePlatform.cmake`: either `configure_file(... COPYONLY)` or
`${CMAKE_COMMAND} -E copy_if_different`. A declaration without this consumer
fails the release audit.
